#include "datagramFraming.h"

class RawDatagrams : public DatagramDecoder {
public:
  void decode(DatagramDirection, const unsigned char* datagram, size_t length,
      std::vector<DatagramRecord>* records) override {
    DatagramRecord record;
    record.event = "datagram";
    record.loggableBytes.assign(reinterpret_cast<const char*>(datagram), length);
    record.length = length;
    records->push_back(record);
  }

  std::string summary() const override {
    return "";
  }
};

std::unique_ptr<DatagramDecoder> createDatagramDecoder(unsigned short, unsigned short) {
  return std::unique_ptr<DatagramDecoder>(new RawDatagrams());
}
