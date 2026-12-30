#pragma once
#include "ota_common.h"

namespace AudioIO {
void setup(WebServer &server, const RobotNetConfig &network);
void stop();
String status();
}
