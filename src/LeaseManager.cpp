#include "LeaseManager.hpp"
#include <iostream>
#include <cstdio>
#include <arpa/inet.h>

std::string macToString(const uint8_t* mac) {
    char text[18];
    snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return text;
}

// Transforma o adresa (numar in ordinea calculatorului) in text, ex. "192.168.100.100"
static std::string ipToString(uint32_t adresa) {
    struct in_addr addr{};
    addr.s_addr = htonl(adresa);
    char text[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &addr, text, sizeof(text));
    return text;
}

bool LeaseManager::init(const std::string& poolId, const std::string& startIp, const std::string& endIp,
                        long long leaseTime, LeaseDatabase* db) {
    // Transformam adresele din text in numere, ca sa putem parcurge intervalul
    struct in_addr start{}, end{};
    if (inet_pton(AF_INET, startIp.c_str(), &start) != 1 || inet_pton(AF_INET, endIp.c_str(), &end) != 1) {
        std::cerr << "[-] Interval de adrese invalid: " << startIp << " - " << endIp << std::endl;
        return false;
    }

    uint32_t primaAdresa = ntohl(start.s_addr);
    uint32_t ultimaAdresa = ntohl(end.s_addr);
    if (primaAdresa > ultimaAdresa || ultimaAdresa - primaAdresa >= 65536) { //refuz un interval invers sau unul prea mare
        std::cerr << "[-] Interval de adrese gresit sau prea mare" << std::endl;
        return false;
    }
    //salvez param si golesc tabelele vechi

    this->poolId = poolId;
    this->leaseTime = leaseTime;
    this->db = db;
    table.clear();
    reservations.clear();

    // Cate un rand LIBER pentru fiecare adresa din interval
    for (uint32_t adresa = primaAdresa; adresa <= ultimaAdresa; adresa++) {
        Lease lease;
        lease.ip = ipToString(adresa);
        lease.poolId = poolId;
        lease.state = STARE_LIBERA;
        table.push_back(lease);
    }

    std::cout << "[+] Pool " << poolId << ": " << table.size() << " adrese ("
              << startIp << " - " << endIp << ")" << std::endl;
    return true;
}

bool LeaseManager::addReservation(const std::string& clientId, const std::string& ip) {
    struct in_addr test{};
    if (inet_pton(AF_INET, ip.c_str(), &test) != 1) {
        std::cerr << "[-] Rezervare cu IP invalid: " << ip << std::endl;
        return false;
    }

    Reservation rezervare;
    rezervare.clientId = clientId;
    rezervare.ip = ip;
    reservations.push_back(rezervare);

    // Adresa rezervata poate fi si in afara intervalului (ex. .50), atunci ii facem un rand nou si se marcheaza ca static, rezervat
    int i = findIndex(ip);
    if (i < 0) {
        Lease lease;
        lease.ip = ip;
        lease.poolId = poolId;
        table.push_back(lease);
        i = (int)table.size() - 1;
    }

    table[i].clientId = clientId;
    table[i].type = LEASE_STATIC;
    table[i].state = STARE_REZERVATA;
    table[i].expireTime = 0;

    std::cout << "[+] Rezervare: " << clientId << " -> " << ip << std::endl;
    return true;
}

// Cauta randul unei adrese in tabela. Intoarce -1 daca adresa nu e in pool.
int LeaseManager::findIndex(const std::string& ip) {
    for (size_t i = 0; i < table.size(); i++) {
        if (table[i].ip == ip) return (int)i;
    }
    return -1;
}

// Cauta rezervarea pentru o adresa. Intoarce -1 daca adresa nu e rezervata.
int LeaseManager::findReservationByIp(const std::string& ip) {
    for (size_t i = 0; i < reservations.size(); i++) {
        if (reservations[i].ip == ip) return (int)i;
    }
    return -1;
}

// Readuce o adresa in starea de repaus: REZERVATA daca are rezervare, altfel LIBERA
void LeaseManager::freeRow(int index) {
    Lease& row = table[index];
    int r = findReservationByIp(row.ip);
    if (r >= 0) {
        row.clientId = reservations[r].clientId;
        row.type = LEASE_STATIC;
        row.state = STARE_REZERVATA;
        row.expireTime = 0;
    } else {
        row.state = STARE_LIBERA;   // clientId ramane, ca acelasi client sa primeasca adresa inapoi
    }
}

void LeaseManager::loadFromDatabase(long long now) {
    if (db == nullptr) return;
    std::vector<Lease> leases = db->loadAll();
    int incarcate = 0;

    for (size_t k = 0; k < leases.size(); k++) { //daca adr nu mai face parte din pool
        int i = findIndex(leases[k].ip);
        if (i < 0) {
            std::cout << "[-] Ignor " << leases[k].ip << " din baza: nu mai face parte din pool" << std::endl;
            continue;
        }

        // Daca intre timp adresa a fost rezervata pentru alt client, rezervarea are prioritate
        int r = findReservationByIp(leases[k].ip);
        if (r >= 0 && reservations[r].clientId != leases[k].clientId && leases[k].state != STARE_INDISPONIBILA) {
            continue;
        }

        table[i] = leases[k];
        Lease& row = table[i];

        // Lease-urile care au expirat cat timp serverul a fost oprit devin libere
        if (row.state == STARE_ALOCATA && row.type == LEASE_DINAMIC && row.expireTime != 0 && row.expireTime <= now) {
            row.state = STARE_LIBERA;
        }
        // Carantina terminata
        if (row.state == STARE_INDISPONIBILA && row.expireTime <= now) {
            row.clientId = "";
            freeRow(i);
        }
        if (row.state == STARE_LIBERA) {
            freeRow(i);
        }
        incarcate++;
    }

    std::cout << "[+] Am incarcat " << incarcate << " lease-uri din baza de date" << std::endl;
}

std::string LeaseManager::offerAddress(const std::string& clientId, const std::string& requestedIp, long long now) {
    int ales = -1;

    // 1. Rezervarea statica a clientului daca nu e in carantina
    for (size_t r = 0; r < reservations.size() && ales < 0; r++) {
        if (reservations[r].clientId == clientId) {
            int i = findIndex(reservations[r].ip);
            if (i >= 0 && table[i].state != STARE_INDISPONIBILA) ales = i;
        }
    }

    // 2. Adresa pe care clientul o are deja (alocata sau oferita)
    for (size_t i = 0; i < table.size() && ales < 0; i++) {
        if (table[i].clientId == clientId &&
            (table[i].state == STARE_ALOCATA || table[i].state == STARE_OFERITA)) {
            ales = (int)i;
        }
    }

    // 3. Adresa pe care clientul a avut-o anterior (acum libera)
    for (size_t i = 0; i < table.size() && ales < 0; i++) {
        if (table[i].clientId == clientId && table[i].state == STARE_LIBERA) {
            ales = (int)i;
        }
    }

    // 4. Adresa ceruta de client in optiunea 50, daca e libera si nu a fost a altui client
    if (ales < 0 && !requestedIp.empty()) {
        int i = findIndex(requestedIp);
        if (i >= 0 && table[i].state == STARE_LIBERA &&
            (table[i].clientId.empty() || table[i].clientId == clientId)) {
            ales = i;
        }
    }

    // 5. Prima adresa libera care nu a fost folosita niciodata
    for (size_t i = 0; i < table.size() && ales < 0; i++) {
        if (table[i].state == STARE_LIBERA && table[i].clientId.empty()) {
            ales = (int)i;
        }
    }

    // 6. Prima adresa libera (chiar daca a mai fost a altui client)
    for (size_t i = 0; i < table.size() && ales < 0; i++) {
        if (table[i].state == STARE_LIBERA) {
            ales = (int)i;
        }
    }

    if (ales < 0) {
        std::cerr << "[-] Pool-ul " << poolId << " este plin, nu pot oferi nicio adresa" << std::endl;
        return "";
    }

    // Daca adresa e deja alocata acestui client nu o mai marcam; o confirma REQUEST-ul
    if (table[ales].state != STARE_ALOCATA) {
        table[ales].state = STARE_OFERITA;
        table[ales].clientId = clientId;
        table[ales].expireTime = now + TIMP_OFERTA;
    }

    // Trebuie adaugat!!: verificarea adresei prin ARP / ping
    return table[ales].ip;
}

bool LeaseManager::confirmAddress(const std::string& clientId, const std::string& ip,
                                  const std::string& hostname, long long now) {
    int i = findIndex(ip);
    if (i < 0) {
        std::cerr << "[-] " << ip << " nu face parte din pool-ul " << poolId << std::endl;
        return false; //srverul trimite NAK
    }

    Lease& row = table[i];
    if (row.state == STARE_INDISPONIBILA) {
        std::cerr << "[-] " << ip << " este in carantina" << std::endl;
        return false;
    }
    // Adresa trebuie sa fie a acestui client (oferita, alocata, rezervata sau avuta anterior)
    if (row.clientId != clientId) {
        std::cerr << "[-] " << ip << " nu apartine clientului " << clientId << std::endl;
        return false;
    }

    row.state = STARE_ALOCATA;
    row.hostname = hostname;
    row.startTime = now;

    if (findReservationByIp(ip) >= 0) {
        row.type = LEASE_STATIC;        // rezervare: nu expira
        row.expireTime = 0;
    } else if (leaseTime == 0) {
        row.type = LEASE_AUTOMAT;       // alocare automata: nu expira
        row.expireTime = 0;
    } else {
        row.type = LEASE_DINAMIC;       // alocare dinamica: expira dupa leaseTime
        row.expireTime = now + leaseTime;
    }

    // Salvam lease-ul in baza de date
    if (db != nullptr) {
        db->saveLease(row);
    }

    std::cout << "[+] Lease confirmat: " << ip << " -> " << clientId << std::endl;
    return true;
}

void LeaseManager::cancelOffer(const std::string& clientId) {
    for (size_t i = 0; i < table.size(); i++) {
        if (table[i].state == STARE_OFERITA && table[i].clientId == clientId) {
            freeRow((int)i); //eliberez ce i am oferit clientului
        }
    }
}

bool LeaseManager::releaseAddress(const std::string& clientId, const std::string& ip, long long now) {
    int i = findIndex(ip);
    if (i < 0 || table[i].state != STARE_ALOCATA || table[i].clientId != clientId) {
        std::cerr << "[-] RELEASE ignorat: " << ip << " nu este alocata clientului " << clientId << std::endl;
        return false;
    }

    freeRow(i);
    if (table[i].state == STARE_LIBERA) {
        table[i].expireTime = now;
    }

    if (db != nullptr) {
        db->releaseLease(ip, now);
    }

    std::cout << "[+] Adresa eliberata: " << ip << std::endl;
    return true;
}

void LeaseManager::declineAddress(const std::string& ip, long long now) {
    int i = findIndex(ip);
    if (i < 0) return;

    Lease& row = table[i];
    row.state = STARE_INDISPONIBILA;
    row.type = LEASE_DINAMIC;
    row.clientId = "";
    row.hostname = "";
    row.startTime = now;
    row.expireTime = now + TIMP_CARANTINA;

    if (db != nullptr) {
        db->saveLease(row);
    }

    std::cout << "[-] Adresa " << ip << " pusa in carantina pentru " << TIMP_CARANTINA << " secunde" << std::endl;
}

int LeaseManager::expireLeases(long long now) {//curatare periodica care parcurge toate randurile
    int eliberate = 0;

    for (size_t i = 0; i < table.size(); i++) {
        Lease& row = table[i];

        if (row.state == STARE_OFERITA && row.expireTime <= now) {
            // Clientul nu a raspuns la oferta
            freeRow((int)i);
            eliberate++;
        } else if (row.state == STARE_ALOCATA && row.type == LEASE_DINAMIC &&
                   row.expireTime != 0 && row.expireTime <= now) {
            // Lease expirat (clientul nu l-a reinnoit)
            std::cout << "[+] Lease expirat: " << row.ip << std::endl;
            row.state = STARE_LIBERA;
            eliberate++;
        } else if (row.state == STARE_INDISPONIBILA && row.expireTime <= now) {
            // Carantina s-a terminat
            row.clientId = "";
            freeRow((int)i);
            eliberate++;
        }
    }

    // Aceleasi modificari si in baza de date
    if (db != nullptr) {
        db->purgeExpired(now);
    }
    return eliberate;
}

long long LeaseManager::getLeaseTime() const {
    return leaseTime;
}

void LeaseManager::printTable() {
    const char* stari[] = {"LIBERA", "OFERITA", "ALOCATA", "REZERVATA", "INDISPONIBILA"};

    std::cout << "--- Tabela de lease-uri (" << poolId << ") ---" << std::endl;
    for (size_t i = 0; i < table.size(); i++) {
        // Afisam doar adresele care au fost folosite
        if (table[i].state == STARE_LIBERA && table[i].clientId.empty()) continue;
        std::cout << "  " << table[i].ip << "  " << stari[table[i].state] << "  " << table[i].clientId << std::endl;
    }
}
