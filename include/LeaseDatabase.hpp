#pragma once
#include <string>
#include <vector>
#include <mutex>
#include <sqlite3.h>
#include "Lease.hpp"

// Salveaza lease-urile intr-un fisier SQLite si le reincarca la pornirea serverului.
// Fiecare functie blocheaza mutex_bd, ca mai multe thread-uri sa poata folosi baza in acelasi timp.
// Ordinea de blocare in server: mutex_lease (LeaseManager) -> mutex_bd, niciodata invers.
class LeaseDatabase {
public:
    ~LeaseDatabase();

    // Deschide (sau creeaza) fisierul bazei de date si tabela "leases"
    bool open(const std::string& path);
    void close();

    // Adauga un lease sau il actualizeaza daca IP-ul exista deja (ACK, reinnoire, DECLINE)
    bool saveLease(const Lease& lease);

    // DHCPRELEASE: adresa devine LIBERA, dar client_id ramane salvat
    bool releaseLease(const std::string& ip, long long now);

    // Sterge complet randul unei adrese
    bool deleteLease(const std::string& ip);

    // Cautari: intorc true daca au gasit lease-ul si il pun in "result"
    bool findByIp(const std::string& ip, Lease& result);
    bool findByClient(const std::string& clientId, Lease& result);

    // Toate lease-urile din baza (la pornirea serverului)
    std::vector<Lease> loadAll();

    // Pentru thread-ul reaper: elibereaza lease-urile expirate si sterge carantinele terminate.
    // Intoarce cate randuri a modificat, sau -1 la eroare.
    int purgeExpired(long long now);

private:
    sqlite3* db = nullptr;     // conexiunea la baza de date
    std::mutex mutex_bd;       // protejeaza baza de date

    bool execSql(const char* sql);
    Lease readRow(sqlite3_stmt* stmt);
};
