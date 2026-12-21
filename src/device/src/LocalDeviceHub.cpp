#include <sti/LocalDeviceHub.h>

#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>

namespace STI::Network
{

LocalDeviceHub::LocalDeviceHub(const HubID& hubID)
	: LocalHub<STI::Device::DeviceID, STI::Device::Device>(hubID),
	  incarnation(boost::uuids::to_string(boost::uuids::random_generator{}()))
{
}

} // namespace STI::Network
