// Discord and Steam do not exist on the Switch: their runtime entry points do nothing here.
#if defined(__SWITCH__)
#include "discord_presence.h"
#include "steam_input_layout.h"

namespace DiscordPresence {
void Initialize(const std::string&, const std::string&) {}
void SetClient(const std::string&) {}
void SetActivity(Activity) {}
void SetJoin(JoinInfo) {}
std::string TakeJoinSecret(uint32_t) { return {}; }
void Reset() {}
void Shutdown() {}
} // namespace DiscordPresence
namespace SteamInputLayout {
void Initialize(bool, uint32_t) {}
void HandleEvents(const AuroraEvent*) {}
void Release() noexcept {}
} // namespace SteamInputLayout
#endif
