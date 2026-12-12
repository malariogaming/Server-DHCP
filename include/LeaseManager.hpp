#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include "Lease.hpp"
#include "LeaseDatabase.hpp"

// Cat timp tinem o adresa OFERITA pana raspunde clientul cu REQUEST (secunde)
const int TIMP_OFERTA = 10;//daca n vine request adresa se elibereaza

// Cat timp sta in carantina o adresa gasita ocupata sau refuzata prin DECLINE (secunde)
const int TIMP_CARANTINA = 300; //5 min

// Rezervare statica: clientul cu acest MAC primeste mereu acest IP
struct Reservation {
    std::string clientId;
    std::string ip;
};

// Transforma MAC-ul din campul chaddr in text, ex. "00:50:56:26:79:f5"
std::string macToString(const uint8_t* mac);

// Tabela de lease-uri din memorie: un rand pentru fiecare adresa din pool.
// Decide ce adresa primeste fiecare client si salveaza deciziile in baza de date.
// Deocamdata este folosit dintr-un singur thread (bucla din main).
class LeaseManager {
public:
    // Creeaza pool-ul cu adresele de la startIp la endIp.
    // leaseTime = 0 inseamna alocare automata (adresele nu expira).
    bool init(const std::string& poolId, const std::string& startIp, const std::string& endIp,
              long long leaseTime, LeaseDatabase* db);

    // Adauga o rezervare statica (se apeleaza dupa init, inainte de loadFromDatabase)
    bool addReservation(const std::string& clientId, const std::string& ip);

    // La pornirea serverului: reface tabela din baza de date
    void loadFromDatabase(long long now);

    // DHCPDISCOVER: alege o adresa si o marcheaza OFERITA (doar in memorie).
    // requestedIp = optiunea 50 (poate fi gol). Intoarce "" daca pool-ul este plin.
    std::string offerAddress(const std::string& clientId, const std::string& requestedIp, long long now);

    // DHCPREQUEST (selectie, repornire, reinnoire): confirma adresa si o salveaza in baza.
    // Intoarce false daca adresa nu poate fi data clientului (serverul raspunde cu NAK).
    bool confirmAddress(const std::string& clientId, const std::string& ip,
                        const std::string& hostname, long long now);

    // DHCPREQUEST catre alt server: clientul a ales alta oferta, o anulam pe a noastra
    void cancelOffer(const std::string& clientId);

    // DHCPRELEASE: clientul elibereaza adresa
    bool releaseAddress(const std::string& clientId, const std::string& ip, long long now);

    // DHCPDECLINE sau conflict gasit la ARP/ping: adresa intra in carantina
    void declineAddress(const std::string& ip, long long now);

    // Curatare periodica: elibereaza ofertele, lease-urile si carantinele expirate.
    // Intoarce cate adrese au fost eliberate.
    int expireLeases(long long now);

    // Durata lease-ului (0 = automat / permanent)
    long long getLeaseTime() const;

    // Afiseaza adresele folosite (pentru depanare si demonstratie)
    void printTable();

private:
    std::vector<Lease> table;               // cate un rand pentru fiecare adresa
    std::vector<Reservation> reservations;  // rezervarile statice
    LeaseDatabase* db = nullptr;            // baza de date (poate lipsi la teste)
    std::string poolId;
    long long leaseTime = 3600;

    int findIndex(const std::string& ip);
    int findReservationByIp(const std::string& ip);
    void freeRow(int index);
};
