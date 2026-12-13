// SPDX-License-Identifier: MIT
// APEX Mesh OS: the one delivery table (written by MyMesh hooks, read by the UI;
// both run in the Arduino loop task, so no locking is needed).
#if APEX_EXTRAS
#include "ApexDelivery.h"
#include "ApexTeam.h"
namespace apex {
DeliveryTable& deliveryTable() {
  static DeliveryTable t;
  return t;
}
TeamTable& teamTable() {   // team positions heard on the team channel (0.3)
  static TeamTable t;
  return t;
}
}  // namespace apex
#endif
