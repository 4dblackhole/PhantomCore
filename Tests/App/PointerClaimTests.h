#pragma once

// SceneGameClient::ClaimsPointer: while a game-wide overlay claims the pointer the Scene gets the keys and none of
// the pointer, and the client's own update still gets all of it; without a claim the Scene gets everything.
int TestPointerClaim();
