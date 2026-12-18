#include "../../NovaSkinRenderer/Api.h"

extern "C" __declspec(dllexport) const nova_skin::Api* WINAPI
NovaSkinGetApi(UINT) noexcept {
  return nullptr;
}
