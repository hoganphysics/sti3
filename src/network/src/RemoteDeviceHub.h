#ifndef STI_NETWORK_REMOTEDEVICEHUB_H
#define STI_NETWORK_REMOTEDEVICEHUB_H

#include <sti/network/Hub.h>
#include <sti/network/HubID.h>
#include <sti/device/Device.h>
#include <sti/device/DeviceID.h>
#include <sti/network/HubTrace.h>
#include <sti/network/DeviceHub.h>
#include "generated/deviceNet.h"
#include "TReferenceHolder.h"

#include <atomic>
#include <memory>
#include <mutex>


namespace STI
{
namespace Network
{


class RemoteDeviceHub : public STI::Network::Hub<STI::Device::DeviceID, STI::Device::Device>,
						public STI::TNetwork::TReferenceHolder<STI::TNetwork::TDeviceHub>	//mixin
{
public:

	RemoteDeviceHub(::STI::TNetwork::TDeviceHub_var deviceHub);

	enum class Policy { Unknown, Legacy, Persistent, Transient };
	bool permitsPublication() const {
		return registration == Policy::Persistent || registration == Policy::Legacy;
	}
	bool exchanged() const { return exchangeComplete.load(); }
	void markExchanged() { exchangeComplete = true; }
	const std::string& incarnationID() const { return incarnation; }
	Policy policy() const { return registration; }
	bool sameInstance(const RemoteDeviceHub& other) const;
	bool addHub(const HubID& id, const std::shared_ptr<DeviceHub>& hub);
	bool removeHub(const HubID& id);

	bool removeNode(const STI::Device::DeviceID& id, const HubTrace& trace);
	bool refresh(const HubTrace& trace);		//local and remote	

	bool distribute(const STI::Device::DeviceID& id, 
		const typename std::shared_ptr<STI::Device::Device>& node,
		const HubTrace& trace, const HubID& first);	
	bool distributeNodes(const HubID& targetHub);
	bool redistributeNodes(const HubTrace& trace);

	const HubID& getID() const;
	bool hasNodeID(const STI::Device::DeviceID& id) const;

	bool ping() const;
	bool isConnectedTo(const HubID& id) const;

	void walk(NodeWalker<STI::Device::DeviceID, STI::Device::Device>& root, const HubTrace& trace) const;

private:

	std::atomic<bool> exchangeComplete{false};
	Policy registration = Policy::Unknown;
	std::string incarnation;

	mutable std::mutex hubMutex;

	mutable HubID hubID;
};


} //Network
} //STI

#endif

