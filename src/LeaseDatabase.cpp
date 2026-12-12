#include "LeaseDatabase.hpp"
#include <iostream>

LeaseDatabase::~LeaseDatabase() {
    close();
}

bool LeaseDatabase::open(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_bd);//se face automat unlock la iesirea din fct sau la return, nu mai necesita fct unlock

    // Daca baza era deja deschisa, o inchidem inainte
    if (db != nullptr) {
        sqlite3_close(db);
        db = nullptr;
    }

    // Deschidem fisierul (daca nu exista, SQLite il creeaza)
    if (sqlite3_open(path.c_str(), &db) != SQLITE_OK) {
        std::cerr << "[-] Nu pot deschide baza de date " << path << ": " << sqlite3_errmsg(db) << std::endl;
        sqlite3_close(db);
        db = nullptr;
        return false;
    }

    // Daca baza e ocupata de alt thread, asteptam pana la 5 secunde in loc sa dam eroare
    sqlite3_busy_timeout(db, 5000);

    // Modul WAL: scrieri mai rapide, iar baza ramane intreaga daca serverul se opreste brusc
    execSql("PRAGMA journal_mode = WAL;");

    // Cream tabela daca nu exista deja
    // CHECK-urile nu lasa valori gresite: state = 1 (OFERITA) nu poate fi salvat
    const char* sqlTabela =
        "CREATE TABLE IF NOT EXISTS leases ("
        "  ip          TEXT PRIMARY KEY,"
        "  client_id   TEXT NOT NULL,"                         // MAC / optiunea 61
        "  hostname    TEXT,"                                  // optiunea 12
        "  pool_id     TEXT NOT NULL,"
        "  type        INTEGER NOT NULL CHECK (type IN (0, 1, 2)),"
        "  state       INTEGER NOT NULL CHECK (state IN (0, 2, 3, 4)),"
        "  start_time  INTEGER NOT NULL,"                      // timp Unix
        "  expire_time INTEGER"                                // NULL = permanent
        ");"
        "CREATE INDEX IF NOT EXISTS idx_client ON leases(client_id);";//ca sa pot gasi repede adresa unui client

    if (!execSql(sqlTabela)) {
        sqlite3_close(db);
        db = nullptr;
        return false;
    }

    std::cout << "[+] Baza de date deschisa: " << path << std::endl;
    return true;
}

void LeaseDatabase::close() {
    std::lock_guard<std::mutex> lock(mutex_bd);
    if (db != nullptr) {
        sqlite3_close(db);
        db = nullptr;
    }
}

// Executa o comanda SQL simpla (fara parametri): begin, commit, create table
bool LeaseDatabase::execSql(const char* sql) {
    char* mesajEroare = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &mesajEroare) != SQLITE_OK) {
        std::cerr << "[-] Eroare SQL: " << (mesajEroare ? mesajEroare : "necunoscuta") << std::endl;
        sqlite3_free(mesajEroare);
        return false;
    }
    return true;
}

// Transforma randul curent dintr-un SELECT intr-o structura Lease
// Ordinea coloanelor: ip, client_id, hostname, pool_id, type, state, start_time, expire_time
Lease LeaseDatabase::readRow(sqlite3_stmt* stmt) {
    Lease lease;
    lease.ip       = (const char*)sqlite3_column_text(stmt, 0);
    lease.clientId = (const char*)sqlite3_column_text(stmt, 1);

    // hostname poate fi NULL
    if (sqlite3_column_type(stmt, 2) != SQLITE_NULL) {
        lease.hostname = (const char*)sqlite3_column_text(stmt, 2);
    }

    lease.poolId    = (const char*)sqlite3_column_text(stmt, 3);
    lease.type      = (LeaseType)sqlite3_column_int(stmt, 4);
    lease.state     = (LeaseState)sqlite3_column_int(stmt, 5);
    lease.startTime = sqlite3_column_int64(stmt, 6);

    // expire_time NULL inseamna permanent, adica 0 in structura noastra
    if (sqlite3_column_type(stmt, 7) != SQLITE_NULL) {
        lease.expireTime = sqlite3_column_int64(stmt, 7);
    }
    return lease;
}

bool LeaseDatabase::saveLease(const Lease& lease) {
    std::lock_guard<std::mutex> lock(mutex_bd);
    if (db == nullptr) return false;

    // Ofertele dureaza cateva secunde, nu are rost sa le salvam
    if (lease.state == STARE_OFERITA) {
        std::cerr << "[-] Starea OFERITA nu se salveaza in baza de date" << std::endl;
        return false;
    }

    // Daca IP-ul nu exista il adaugam, altfel actualizam randul existent
    // Valorile se pun prin parametri (?1, ?2 ...), nu lipite in text
    const char* sql =
        "INSERT INTO leases (ip, client_id, hostname, pool_id, type, state, start_time, expire_time) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8) "
        "ON CONFLICT(ip) DO UPDATE SET "
        "client_id = excluded.client_id, hostname = excluded.hostname, pool_id = excluded.pool_id, "
        "type = excluded.type, state = excluded.state, "
        "start_time = excluded.start_time, expire_time = excluded.expire_time;";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[-] Eroare saveLease: " << sqlite3_errmsg(db) << std::endl;
        return false;
    }

    sqlite3_bind_text(stmt, 1, lease.ip.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, lease.clientId.c_str(), -1, SQLITE_TRANSIENT);

    if (lease.hostname.empty()) {
        sqlite3_bind_null(stmt, 3);
    } else {
        sqlite3_bind_text(stmt, 3, lease.hostname.c_str(), -1, SQLITE_TRANSIENT);
    }

    sqlite3_bind_text(stmt, 4, lease.poolId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 5, lease.type);
    sqlite3_bind_int(stmt, 6, lease.state);
    sqlite3_bind_int64(stmt, 7, lease.startTime);

    // expireTime = 0 inseamna permanent, adica NULL in baza
    if (lease.expireTime == 0) {
        sqlite3_bind_null(stmt, 8);
    } else {
        sqlite3_bind_int64(stmt, 8, lease.expireTime);
    }

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    if (!ok) {
        std::cerr << "[-] Eroare saveLease: " << sqlite3_errmsg(db) << std::endl;
    }
    sqlite3_finalize(stmt);
    return ok;
}

bool LeaseDatabase::releaseLease(const std::string& ip, long long now) {
    std::lock_guard<std::mutex> lock(mutex_bd);
    if (db == nullptr) return false;

    // Se elibereaza doar o adresa ALOCATA (state = 2):
    //  - dinamica / automata -> LIBERA (0), expire_time = momentul eliberarii, client_id ramane
    //  - statica (type = 1)  -> REZERVATA (3), ca adresa sa nu fie data altui client
    const char* sql =
        "UPDATE leases SET "
        "state = CASE type WHEN 1 THEN 3 ELSE 0 END, "
        "expire_time = CASE type WHEN 1 THEN NULL ELSE ?2 END "
        "WHERE ip = ?1 AND state = 2;";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[-] Eroare releaseLease: " << sqlite3_errmsg(db) << std::endl;
        return false;
    }

    sqlite3_bind_text(stmt, 1, ip.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, now);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    if (!ok) {
        std::cerr << "[-] Eroare releaseLease: " << sqlite3_errmsg(db) << std::endl;
    } else if (sqlite3_changes(db) == 0) {
        // Clientul a eliberat o adresa pe care nu o avea alocata
        std::cerr << "[-] RELEASE pentru " << ip << ", dar adresa nu era alocata" << std::endl;
        ok = false;
    }
    sqlite3_finalize(stmt);
    return ok;
}

bool LeaseDatabase::deleteLease(const std::string& ip) {
    std::lock_guard<std::mutex> lock(mutex_bd);
    if (db == nullptr) return false;

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "DELETE FROM leases WHERE ip = ?1;", -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[-] Eroare deleteLease: " << sqlite3_errmsg(db) << std::endl;
        return false;
    }

    sqlite3_bind_text(stmt, 1, ip.c_str(), -1, SQLITE_TRANSIENT);

    bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    if (!ok) {
        std::cerr << "[-] Eroare deleteLease: " << sqlite3_errmsg(db) << std::endl;
    }
    sqlite3_finalize(stmt);
    return ok;
}

bool LeaseDatabase::findByIp(const std::string& ip, Lease& result) {
    std::lock_guard<std::mutex> lock(mutex_bd);
    if (db == nullptr) return false;

    const char* sql =
        "SELECT ip, client_id, hostname, pool_id, type, state, start_time, expire_time "
        "FROM leases WHERE ip = ?1;";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[-] Eroare findByIp: " << sqlite3_errmsg(db) << std::endl;
        return false;
    }

    sqlite3_bind_text(stmt, 1, ip.c_str(), -1, SQLITE_TRANSIENT);

    bool gasit = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        result = readRow(stmt);
        gasit = true;
    }
    sqlite3_finalize(stmt);
    return gasit;
}

bool LeaseDatabase::findByClient(const std::string& clientId, Lease& result) {
    std::lock_guard<std::mutex> lock(mutex_bd);
    if (db == nullptr) return false;

    // Cel mai recent lease al clientului (adresele INDISPONIBILE nu conteaza)
    const char* sql =
        "SELECT ip, client_id, hostname, pool_id, type, state, start_time, expire_time "
        "FROM leases WHERE client_id = ?1 AND state != 4 "
        "ORDER BY start_time DESC LIMIT 1;";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[-] Eroare findByClient: " << sqlite3_errmsg(db) << std::endl;
        return false;
    }

    sqlite3_bind_text(stmt, 1, clientId.c_str(), -1, SQLITE_TRANSIENT);

    bool gasit = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        result = readRow(stmt);
        gasit = true;
    }
    sqlite3_finalize(stmt);
    return gasit;
}

std::vector<Lease> LeaseDatabase::loadAll() {
    std::lock_guard<std::mutex> lock(mutex_bd);
    std::vector<Lease> leases;
    if (db == nullptr) return leases;

    const char* sql =
        "SELECT ip, client_id, hostname, pool_id, type, state, start_time, expire_time "
        "FROM leases ORDER BY ip;";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[-] Eroare loadAll: " << sqlite3_errmsg(db) << std::endl;
        return leases;
    }

    // Citim rand cu rand pana la final
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        leases.push_back(readRow(stmt));
    }
    sqlite3_finalize(stmt);
    return leases;
}

int LeaseDatabase::purgeExpired(long long now) {
    std::lock_guard<std::mutex> lock(mutex_bd);
    if (db == nullptr) return -1;

    // Facem ambele modificari intr-o singura tranzactie: ori se aplica amandoua, ori niciuna
    if (!execSql("BEGIN;")) return -1;

    int modificate = 0;
    sqlite3_stmt* stmt = nullptr;

    // 1. Lease-urile dinamice ALOCATE care au expirat devin LIBERE (client_id ramane)
    const char* sqlExpirate =
        "UPDATE leases SET state = 0 "
        "WHERE state = 2 AND type = 0 AND expire_time IS NOT NULL AND expire_time <= ?1;";

    if (sqlite3_prepare_v2(db, sqlExpirate, -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[-] Eroare purgeExpired: " << sqlite3_errmsg(db) << std::endl;
        execSql("ROLLBACK;");
        return -1;
    }
    sqlite3_bind_int64(stmt, 1, now);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        std::cerr << "[-] Eroare purgeExpired: " << sqlite3_errmsg(db) << std::endl;
        sqlite3_finalize(stmt);
        execSql("ROLLBACK;");
        return -1;
    }
    modificate += sqlite3_changes(db);
    sqlite3_finalize(stmt);

    // 2. Adresele INDISPONIBILE cu carantina terminata se sterg din baza
    const char* sqlCarantina =
        "DELETE FROM leases "
        "WHERE state = 4 AND expire_time IS NOT NULL AND expire_time <= ?1;";

    if (sqlite3_prepare_v2(db, sqlCarantina, -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[-] Eroare purgeExpired: " << sqlite3_errmsg(db) << std::endl;
        execSql("ROLLBACK;");
        return -1;
    }
    sqlite3_bind_int64(stmt, 1, now);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        std::cerr << "[-] Eroare purgeExpired: " << sqlite3_errmsg(db) << std::endl;
        sqlite3_finalize(stmt);
        execSql("ROLLBACK;");
        return -1;
    }
    modificate += sqlite3_changes(db);
    sqlite3_finalize(stmt);

    if (!execSql("COMMIT;")) {
        execSql("ROLLBACK;");
        return -1;
    }
    return modificate;
}
