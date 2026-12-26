#ifndef VOICE_MODULE_H
#define VOICE_MODULE_H

#include <HardwareSerial.h>

class VoiceModule {
private:
  HardwareSerial &serial;   ///< 硬件串口引用，用于与语音模块通信
  int rxPin;                ///< 串口接收引脚
  int txPin;                ///< 串口发送引脚
  unsigned long baudRate;   ///< 串口通信波特率

public:
  VoiceModule(HardwareSerial &serialPort, int rx, int tx, unsigned long baud = 115200);
  void begin();
  void sendCommand(char msg_ID, char command);
  bool available();
  char readCommand();
};

#endif
