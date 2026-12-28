#pragma once
// Finds the PCs running beam on the local network, so nobody has to type a code there.
//
// Windows' own mDNS service does the network part (DNS-SD, "_beam._udp.local"), which needs no
// firewall rule. What it finds is unauthenticated: anybody on the network can claim any name and
// key. It is only a suggestion until both owners compare pair_number().

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "config.h"

namespace beam {

// The computer's name.
std::string pc_name();
// Whether other PCs show this name: it also becomes a file name in their Send to menu.
bool usable_name(const std::string& name);

// Sixteen digits both PCs show while pairing, the same on each. An impostor between them has other
// keys, so other digits. It may choose one key for each side, so some 10^8 tries for each would find two that match: slow
// on purpose, which makes that about a year of processor time. Invites (invite.h) have no such limit.
// Empty when there is no memory for it.
std::string pair_number(const Key& a, const Key& b);

class Discovery {
public:
    // `on_change` gets everything found so far, other than `own`, on a system thread.
    // `name`: lets the others find this PC, under this name. Empty: only searches.
    static std::unique_ptr<Discovery> start(const Key& own, const std::string& name,
                                            std::function<void(std::vector<Peer>)> on_change, std::string& error);
    ~Discovery();  // No on_change after this.

private:
    struct State;
    explicit Discovery(State* state) : state_(state) {}
    State* state_;
};

}  // namespace beam
