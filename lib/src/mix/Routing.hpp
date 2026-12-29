#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

// One source a listener hears, with its Mixer weight.
struct MixSource {
    std::string clientId;
    std::uint8_t weight = 0;

    bool operator==(const MixSource& other) const = default;
};

// Mixer weight for a volume percent, in 1/128 units; saturates at 255.
std::uint8_t getWeightFromVolume(int volumePercent);

// Who hears whom: the mix of every listener.
class Routing {
  public:
    // Mixes by listener id; sources with weight 0 are dropped.
    explicit Routing(const std::map<std::string, std::vector<MixSource>>& mixesByListener);

    // Sources the listener hears, sorted by client id.
    std::vector<MixSource> getMix(const std::string& listenerId) const;

    // True when the listener hears nobody, so the server sends it no RTP.
    bool isSilent(const std::string& listenerId) const;

    // True when at least one listener hears the client.
    bool needsRtpFrom(const std::string& clientId) const;

    bool operator==(const Routing& other) const = default;

  private:
    std::map<std::string, std::vector<MixSource>> mixesByListener_;
};
