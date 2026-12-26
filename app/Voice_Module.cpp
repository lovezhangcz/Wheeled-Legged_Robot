#include "Voice_Module.h"

/**
 * @brief 构造函数
 * @param serialPort 硬件串口对象引用
 * @param pin_rx 接收引脚
 * @param pin_tx 发送引脚
 * @param baud 串口通信波特率
 */
VoiceModule::VoiceModule(HardwareSerial &serialPort, int pin_rx, int pin_tx, unsigned long baud)
  : serial(serialPort), rxPin(pin_rx), txPin(pin_tx), baudRate(baud) {
  // 构造函数体
}

  /**
   * @brief 初始化语音模块
   * @details 配置串口参数并启动串口通信
   */
  void VoiceModule::begin(){
    serial.begin(baudRate, SERIAL_8N1, rxPin, txPin);
  }
  
  /**
   * @brief 发送音频指令
   * @param msg_ID 消息ID
   * @param command 指令
   */
  void VoiceModule::sendCommand(char msg_ID, char command){
    uint8_t command_bytes[] = {0xAA, 0x55, msg_ID, command, 0x55, 0xAA};
    serial.write(command_bytes, sizeof(command_bytes));
  }

  /**
   * @brief 检查是否有可用数据
   * @return bool 有数据返回true，否则返回false
   */
  bool VoiceModule::available(){
    return serial.available();
  }
  
  /**
   * @brief 读取命令
   * @return char 读取到的命令字节
   */
  char VoiceModule::readCommand(){
    return serial.read();
  }
