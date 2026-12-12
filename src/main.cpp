#include <iostream>
#include <unistd.h>
#include <vector>
#include <iomanip>
#include <ctime>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include "NetworkSocket.hpp"
#include "DhcpPacket.hpp"
#include "LeaseDatabase.hpp"
#include "LeaseManager.hpp"
#include <arpa/inet.h>

// Setarile serverului (mai tarziu vor fi citite din fisierul de configurare)
const char* SERVER_IP      = "192.168.100.1";
const char* POOL_START     = "192.168.100.100";
const char* POOL_END       = "192.168.100.200";
const long long LEASE_TIME = 3600;            // secunde (0 = alocare automata, permanenta)
const char* DB_PATH        = "leases.db";
const int INTERVAL_CURATARE = 5;              // la cate secunde verificam lease-urile expirate

// Parametrii de retea trimisi clientilor (optiunile DHCP)
const std::vector<uint8_t> MASCA     = {255, 255, 255, 0};            // optiunea 1
const std::vector<uint8_t> GATEWAY   = {192, 168, 100, 1};            // optiunea 3
const std::vector<uint8_t> DNS       = {8, 8, 8, 8, 8, 8, 4, 4};      // optiunea 6 (doua servere DNS)
const std::string DOMENIU            = "lab.local";                   // optiunea 15
const std::vector<uint8_t> BROADCAST = {192, 168, 100, 255};          // optiunea 28
const std::vector<uint8_t> NTP       = {192, 168, 100, 1};            // optiunea 42

// Transforma un numar de 32 de biti in 4 octeti (pentru optiuni precum 51 - Lease Time)
std::vector<uint8_t> numarPe4Octeti(uint32_t valoare) {
    return { (uint8_t)(valoare >> 24), (uint8_t)(valoare >> 16), (uint8_t)(valoare >> 8), (uint8_t)valoare };
}

// Transforma o optiune de 4 octeti (ex. optiunea 50) intr-o adresa IP text
std::string ipDinOptiune(const std::vector<uint8_t>& opt) {
    if (opt.size() != 4) return "";
    char text[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, opt.data(), text, sizeof(text));
    return text;
}

// Transforma un camp din header (ex. ciaddr) intr-o adresa IP text; 0.0.0.0 inseamna gol
std::string ipDinHeader(uint32_t adresa) {
    if (adresa == 0) return "";
    char text[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &adresa, text, sizeof(text));
    return text;
}

// Verifica daca clientul a cerut o anumita optiune in lista de parametri (optiunea 55)
bool clientulACerut(const std::vector<uint8_t>& listaCeruta, uint8_t cod) {
    for (size_t i = 0; i < listaCeruta.size(); i++) {
        if (listaCeruta[i] == cod) return true;
    }
    return false;
}

// Adauga in raspuns (OFFER sau ACK) parametrii de retea si duratele lease-ului.
// Optiunile 1, 3, 6, 51, 58, 59 se trimit mereu; 15, 28, 42 doar daca le cere clientul.
void adaugaParametriRetea(DhcpPacket& raspuns, const DhcpPacket& cerere) {
    raspuns.addOption(1, MASCA);    // Subnet Mask
    raspuns.addOption(3, GATEWAY);  // Router / Gateway
    raspuns.addOption(6, DNS);      // Servere DNS

    if (LEASE_TIME == 0) {
        // Alocare automata: durata infinita, fara T1 si T2 (clientul nu trebuie sa reinnoiasca)
        raspuns.addOption(51, numarPe4Octeti(0xFFFFFFFF));
    } else {
        uint32_t t1 = (uint32_t)(LEASE_TIME / 2);       // T1 = 0,5 * L
        uint32_t t2 = (uint32_t)(LEASE_TIME * 7 / 8);   // T2 = 0,875 * L
        raspuns.addOption(51, numarPe4Octeti((uint32_t)LEASE_TIME)); // Lease Time
        raspuns.addOption(58, numarPe4Octeti(t1));                   // Renewal Time (T1)
        raspuns.addOption(59, numarPe4Octeti(t2));                   // Rebinding Time (T2)
    }

    // Optiunea 55 = lista de parametri ceruti de client
    auto listaCeruta = cerere.getOption(55);
    if (clientulACerut(listaCeruta, 15)) {
        raspuns.addOption(15, std::vector<uint8_t>(DOMENIU.begin(), DOMENIU.end())); // Domain Name
    }
    if (clientulACerut(listaCeruta, 28)) {
        raspuns.addOption(28, BROADCAST); // Broadcast Address
    }
    if (clientulACerut(listaCeruta, 42)) {
        raspuns.addOption(42, NTP);       // Servere NTP
    }
}

// Trimite raspunsul prin Broadcast pe portul clientului (68)
void trimiteBroadcast(int sockfd, const DhcpPacket& raspuns, const char* nume) {
    auto responseBuffer = raspuns.serialize();//transforma pachetul in octeti

    struct sockaddr_in bcast_addr{};//trimit prin broadcast pt ca clientul nu are adr
    bcast_addr.sin_family = AF_INET;
    bcast_addr.sin_port = htons(68);
    bcast_addr.sin_addr.s_addr = inet_addr("255.255.255.255");

    ssize_t sent = sendto(sockfd, responseBuffer.data(), responseBuffer.size(), 0,
                          (struct sockaddr*)&bcast_addr, sizeof(bcast_addr));

    if (sent > 0) {
        std::cout << "    [+] " << nume << " trimis cu succes (" << sent << " octeti)!" << std::endl;
    } else {
        perror("    [-] Eroare la trimiterea raspunsului");
    }
}

int main() {
    std::string interface = "ens33";
    std::cout << "Pornire DHCP Server pe interfata " << interface << "..." << std::endl;

    // Deschidem baza de date cu lease-uri
    LeaseDatabase db;
    if (!db.open(DB_PATH)) {
        std::cerr << "Esec la deschiderea bazei de date." << std::endl;
        return 1;
    }

    // Cream pool-ul si refacem lease-urile salvate inainte de oprire
    LeaseManager leaseManager;
    if (!leaseManager.init("lan", POOL_START, POOL_END, LEASE_TIME, &db)) {
        return 1;
    }
    // Exemplu de rezervare statica (MAC -> IP):
    leaseManager.addReservation("00:50:56:26:79:f5", "192.168.100.50");
    leaseManager.loadFromDatabase(time(nullptr));
    leaseManager.printTable();

    int sockfd = createDhcpSocket(interface);
    if (sockfd < 0) {
        std::cerr << "Esec la initializarea serverului. Trebuie rulat cu sudo!" << std::endl;
        return 1;
    }

    // recvfrom asteapta cel mult 1 secunda, ca bucla sa poata curata periodic lease-urile expirate
    struct timeval timeout{};
    timeout.tv_sec = 1;
    setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    std::cout << "Socket deschis cu succes! Gata pentru a primi pachete DHCP." << std::endl;

    time_t ultimaCuratare = time(nullptr);//retine mom cand s a facult utlima curatare

    while (true) {
        // Curatarea periodica: oferte neconfirmate, lease-uri expirate, carantine terminate
        time_t acum = time(nullptr);
        if (acum - ultimaCuratare >= INTERVAL_CURATARE) {
            int eliberate = leaseManager.expireLeases(acum);
            if (eliberate > 0) {
                std::cout << "[+] Curatare: " << eliberate << " adrese eliberate" << std::endl;
                leaseManager.printTable();
            }
            ultimaCuratare = acum;
        }

        std::vector<uint8_t> buffer(2048); // Buffer mare pentru orice pachet DHCP
        struct sockaddr_in client_addr{};
        socklen_t client_len = sizeof(client_addr);

        // Asteapta un pachet pe portul 67 (cel mult 1 secunda, apoi reia bucla)
        ssize_t bytes_received = recvfrom(sockfd, buffer.data(), buffer.size(), 0,
                                        (struct sockaddr*)&client_addr, &client_len);

        if (bytes_received > 0) {
            DhcpPacket packet;
            if (packet.parse(buffer.data(), bytes_received)) {
                std::cout << "[+] Am primit un pachet de " << bytes_received << " octeti!" << std::endl;

                // Afisam MAC-ul clientului din campul chaddr (Client Hardware Address)
                std::string clientId = macToString(packet.header.chaddr);
                std::cout << "    MAC Client: " << clientId << std::endl;

                // Optiunea 53 contine DHCP Message Type (1 = Discover, 3 = Request, etc...)
                auto msgType = packet.getOption(53);
                if (!msgType.empty()) {
                    std::cout << "    Tip Mesaj DHCP (Opt 53): " << (int)msgType[0] << std::endl;
                    acum = time(nullptr);

                    // Daca este DHCPDISCOVER (1), raspundem cu DHCPOFFER (2)
                    if (msgType[0] == 1) {
                        std::cout << "    => Am detectat DHCPDISCOVER. Construiesc DHCPOFFER..." << std::endl;

                        // Alegem adresa din pool (optiunea 50 = adresa ceruta de client, daca exista)
                        std::string adresaCeruta = ipDinOptiune(packet.getOption(50));
                        std::string ip = leaseManager.offerAddress(clientId, adresaCeruta, acum);

                        if (ip.empty()) {
                            std::cout << "    [-] Nu am nicio adresa libera, nu raspund." << std::endl;
                        } else {
                            DhcpPacket offer;
                            offer.header = packet.header; // Pastram xid-ul (Transaction ID) si MAC-ul clientului

                            offer.header.op = 2; // BOOTREPLY (Serverul raspunde)
                            offer.header.yiaddr = inet_addr(ip.c_str()); // Adresa oferita clientului
                            offer.header.siaddr = inet_addr(SERVER_IP);//adr server

                            // Adaugam Optiunile DHCP specifice ofertei
                            offer.addOption(53, {2}); // Tip Mesaj: DHCPOFFER
                            offer.addOption(54, {192, 168, 100, 1}); // Server Identifier
                            adaugaParametriRetea(offer, packet); // Masca, gateway, DNS, lease, T1, T2...

                            std::cout << "    Oferim adresa " << ip << std::endl;
                            trimiteBroadcast(sockfd, offer, "DHCPOFFER");
                        }
                    }
                    else if (msgType[0] == 3) {
                        std::cout << "    => Am detectat DHCPREQUEST." << std::endl;

                        std::string serverId = ipDinOptiune(packet.getOption(54));
                        std::string adresaCeruta = ipDinOptiune(packet.getOption(50));

                        if (!serverId.empty() && serverId != SERVER_IP) {
                            // Clientul a ales oferta altui server: o anulam pe a noastra
                            std::cout << "    Clientul a ales serverul " << serverId << ", anulam oferta." << std::endl;
                            leaseManager.cancelOffer(clientId);
                        } else {
                            // Selectie / repornire: adresa e in optiunea 50
                            // Reinnoire (T1) / realocare (T2): adresa e in ciaddr
                            std::string ip = adresaCeruta;
                            if (ip.empty()) {
                                ip = ipDinHeader(packet.header.ciaddr);
                            }

                            // Optiunea 12 = numele calculatorului clientului
                            auto opt12 = packet.getOption(12);
                            std::string hostname(opt12.begin(), opt12.end());

                            if (!ip.empty() && leaseManager.confirmAddress(clientId, ip, hostname, acum)) {
                                DhcpPacket ack;
                                ack.header = packet.header; // Pastram xid-ul si MAC-ul clientului

                                ack.header.op = 2; // BOOTREPLY
                                ack.header.yiaddr = inet_addr(ip.c_str()); // Confirmam adresa IP alocata
                                ack.header.siaddr = inet_addr(SERVER_IP);

                                // Adaugam Optiunile DHCP specifice confirmarii
                                ack.addOption(53, {5}); // Tip Mesaj: DHCPACK (5)
                                ack.addOption(54, {192, 168, 100, 1}); // Server Identifier
                                adaugaParametriRetea(ack, packet); // Masca, gateway, DNS, lease, T1, T2...

                                trimiteBroadcast(sockfd, ack, "DHCPACK");
                                leaseManager.printTable();
                            } else {
                                // Adresa nu poate fi data clientului: raspundem cu DHCPNAK (6)
                                DhcpPacket nak;
                                nak.header = packet.header;
                                nak.header.op = 2;
                                nak.header.ciaddr = 0;
                                nak.header.yiaddr = 0;
                                nak.header.siaddr = 0;

                                nak.addOption(53, {6}); // Tip Mesaj: DHCPNAK
                                nak.addOption(54, {192, 168, 100, 1}); // Server Identifier

                                trimiteBroadcast(sockfd, nak, "DHCPNAK");
                            }
                        }
                    }
                    else if (msgType[0] == 4) {
                        // DHCPDECLINE: clientul a gasit adresa ocupata in retea
                        std::string ip = ipDinOptiune(packet.getOption(50));
                        std::cout << "    => Am detectat DHCPDECLINE pentru " << ip << std::endl;
                        leaseManager.declineAddress(ip, acum);
                    }
                    else if (msgType[0] == 7) {
                        // DHCPRELEASE: clientul elibereaza adresa (aflata in ciaddr), nu se raspunde
                        std::string ip = ipDinHeader(packet.header.ciaddr);
                        std::cout << "    => Am detectat DHCPRELEASE pentru " << ip << std::endl;
                        leaseManager.releaseAddress(clientId, ip, acum);
                        leaseManager.printTable();
                    }
                }
                std::cout << "--------------------------------------------------\n";
            }
        }
    }

    close(sockfd);
    return 0;
}
