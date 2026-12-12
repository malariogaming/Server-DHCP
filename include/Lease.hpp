#pragma once
#include <string>

// Tipul alocarii (coloana "type" din baza de date)
enum LeaseType {
    LEASE_DINAMIC = 0,   // adresa expira dupa lease_time
    LEASE_STATIC  = 1,   // rezervare MAC -> IP din fisierul de configurare
    LEASE_AUTOMAT = 2    // adresa permanenta (optiunea 51 = 0xFFFFFFFF)
};

// Starea unei adrese (coloana "state" din baza de date)
enum LeaseState {
    STARE_LIBERA        = 0,   // poate fi oferita (dupa RELEASE pastram totusi client_id)
    STARE_OFERITA       = 1,   // doar in memorie, NU se salveaza in baza de date
    STARE_ALOCATA       = 2,   // clientul are un lease activ
    STARE_REZERVATA     = 3,   // rezervare statica
    STARE_INDISPONIBILA = 4    // conflict ARP/ping sau DHCPDECLINE (carantina)
};

// Un rand din tabela "leases"
struct Lease {
    std::string ip;          // ex. "192.168.100.101"
    std::string clientId;    // MAC-ul clientului sau optiunea 61
    std::string hostname;    // optiunea 12 (poate fi gol)
    std::string poolId;      // ex. "lan"
    LeaseType type = LEASE_DINAMIC;
    LeaseState state = STARE_LIBERA;
    long long startTime = 0;     // timp Unix (secunde)
    long long expireTime = 0;    // timp Unix; 0 = nu expira niciodata
};
