#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>

#define SERVICE_UUID "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"            // NUS Service UUID
#define CHARACTERISTIC_UUID_RX "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"  // RX Characteristic (WRITE)

//蓝牙指令，为0时表示无指令
unsigned char BlueTooth_command = 0;

//蓝牙连接状态改变时，回调函数
class MyServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *pServer) {
    Serial.println("Client connected");
  }

  void onDisconnect(BLEServer *pServer) {
    Serial.println("Client disconnected");
    BLEDevice::startAdvertising();  // 重新开始广播以便客户端可以重新连接
  }
};

//蓝牙接收到消息时，回调该函数
class MyCharacteristicCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *pCharacteristic) {
    std::string value = pCharacteristic->getValue().c_str();
    if (value.length() > 0) {
      for (int i = 0; i < value.length(); i++) {
        BlueTooth_command = value[i];
        Serial.println(BlueTooth_command);
      }
    }
  }
};

//蓝牙初始化
void bluetooth_init() {
  BLEDevice::init("ZHX_TEC");
  BLEServer *pServer = BLEDevice::createServer();
  pServer->setCallbacks(new MyServerCallbacks());
  BLEService *pService = pServer->createService(SERVICE_UUID);
  // 配置 RX 特征（客户端写入）
  BLECharacteristic *pRxCharacteristic = pService->createCharacteristic(
    CHARACTERISTIC_UUID_RX,
    BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR  // 允许无响应写入
  );
  pRxCharacteristic->setCallbacks(new MyCharacteristicCallbacks());
  pService->start();
  // 配置广播参数
  BLEAdvertising *pAdvertising = BLEDevice::getAdvertising();
  pAdvertising->addServiceUUID(SERVICE_UUID);
  pAdvertising->setScanResponse(true);
  pAdvertising->start();
  Serial.println("BLE server started");
}
