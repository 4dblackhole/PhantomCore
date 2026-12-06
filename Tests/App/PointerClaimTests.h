#pragma once

// SceneGameClient::ClaimsPointer: while a game-wide overlay claims the pointer the Scene gets the keys and none of
// the pointer, and the client's own update still gets all of it; a press the Scene got stays the Scene's (the
// overlay is not asked) until it is released.
int TestPointerClaim();
