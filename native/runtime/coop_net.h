// Online co-op's connection (coop_net.cpp): a room of up to four players, each playing their own game, passing each
// other a small state many times a second (albw/coop.cpp makes it and draws what comes). Three ways to connect:
//   - the private relay: a room code from the gminustwo ports' room service, play through Cloudflare's relay (no player
//     sees another's address);
//   - direct when possible: the same room codes, each player's copy connected to the host's directly where a path works;
//   - an address: the host's own UDP port, on the same network, over a VPN or with that port forwarded (no service).
// The host's copy is the middle: the others send to it, and it passes each state on.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace CoopNet {

constexpr int kPlayers = 4;          // the host and three more
constexpr int kStateMax = 1200;      // the largest message of the game's
constexpr int kKinds = 10;           // its first byte: what kind it is (below kKinds)
constexpr int kNameMax = 16;
constexpr int kPort = 24874;         // an address's port unless it names another

enum Mode { Relay = 0, Direct = 1, Address = 2 };

struct Settings {
    int mode = Relay;
    bool listed = false;             // the room shown in the public list
    std::string name;                // this player's
};

enum Phase { Off = 0, Connecting = 1, InRoom = 2 };

struct Player {
    bool here = false;
    std::string name;
    std::string route;               // this copy's own link to them: "relay", "direct" or "" (the others': through the host)
    int ping_ms = -1;
};

struct Status {
    int phase = Off;
    bool host = false;
    int mode = Relay;
    std::string code;                // the room's code (Relay, Direct)
    std::string address;             // the host with an address: what to give the others on this network ("" unknown)
    int self = -1;                   // this player's number (0: the host)
    Player players[kPlayers];
    std::string message;             // what went wrong last, in words ("" nothing)
    unsigned serial = 0;             // changes with each player's coming and going
};

struct Room { std::string code, name; int players = 0, max = 0; };

bool RoomsAvailable();               // built with the WebRTC library (else only an address)

// (any thread) start, join, leave. Join: a room code, or with Address the host's "address" or "address:port".
void Host(const Settings& settings);
void Join(const Settings& settings, const std::string& where);
void JoinAny(const Settings& settings);   // into a public room that has space, the fullest (room codes only)
void Leave();
void SetName(const std::string& name);
Status GetStatus();
bool Active();                       // in a room, or getting into one (cheap: an atomic)
int OthersHere();                    // how many others are in the room (cheap)

// The public list: asked for while the menu shows it (each call keeps it fresh for a few seconds); the rooms known.
std::vector<Room> PublicRooms();

// (the game's thread) a message to everyone, its first byte its kind: one not sent yet is replaced by a newer one of its
// kind (so each says all that matters now); and what came from another since the last call, oldest first
void Send(const void* state, int size);
bool Take(int player, std::vector<uint8_t>& state);

// "name joined" and the like, once each, for the screen (empty: none)
std::string TakeNotice();
void Tell(const std::string& text);  // one more of those

std::string CleanName(const std::string& name);   // printable, at most kNameMax, never empty ("Player")
std::string CleanCode(const std::string& code);   // six letters and digits in capitals, or ""

void Shutdown();                     // the program's end

}  // namespace CoopNet
