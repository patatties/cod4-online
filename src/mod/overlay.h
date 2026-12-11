#pragma once

namespace overlay {

// Called with the IDirect3D9 the game just created; hooks device creation to draw the version.
void OnDirect3DCreated(void* d3d);

}  // namespace overlay
