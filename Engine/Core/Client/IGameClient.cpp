#include "Client/IGameClient.h"

namespace PhantomCore
{
IGameClient::~IGameClient() = default;

void IGameClient::OnSessionEnding() noexcept
{
}

} // namespace PhantomCore
