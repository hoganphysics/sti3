#ifndef STI_TNETWORK_TDEVICEHUB_I_H
#define STI_TNETWORK_TDEVICEHUB_I_H

#include "generated/deviceNet.h"

#include <sti/device/Device.h>
#include <sti/LocalDeviceHub.h>
#include <sti/network/DeviceHub.h>

#include <memory>
#include <functional>
#include <mutex>
#include <set>


namespace STI
{
namespace TNetwork
{


class TDeviceHub_i : public POA_STI::TNetwork::TDeviceHubWithPolicy,
					 public PortableServer::RefCountServantBase
{
public:

	TDeviceHub_i(const std::shared_ptr<STI::Network::LocalDeviceHub>& hub, bool transient = false);
	THubPolicy* registrationPolicy() override;

	using Peer = std::shared_ptr<STI::Network::DeviceHub>;
	using ID = STI::Network::HubID;
	void acceptLinks(bool enabled);
	Peer snapshot(const ID& id);
	bool install(const ID& id, const Peer& expected, const Peer& candidate);
	bool publish(const ID& id, const Peer& expected, const std::function<bool()>& bind, bool initialOnly = false);
	~TDeviceHub_i();

	::CORBA::Boolean addHub(const ::STI::TNetwork::TDeviceHubID& hubID, ::STI::TNetwork::TDeviceHub_ptr hub);
	::CORBA::Boolean removeHub(const ::STI::TNetwork::TDeviceHubID& hubID);
	::CORBA::Boolean refreshNetwork(const ::STI::TNetwork::TDeviceHubTrace& trace);
	::CORBA::Boolean distribute(const ::STI::TNetwork::TDeviceID& devID, ::STI::TNetwork::TDevice_ptr node, const ::STI::TNetwork::TDeviceHubTrace& trace, const ::STI::TNetwork::TDeviceHubID& first);
	::CORBA::Boolean distributeNodes(const ::STI::TNetwork::TDeviceHubID& targetHub);
	::CORBA::Boolean redistributeNodes(const ::STI::TNetwork::TDeviceHubTrace& trace);
	::CORBA::Boolean removeNode(const ::STI::TNetwork::TDeviceID& devID, const ::STI::TNetwork::TDeviceHubTrace& trace);
	TDeviceHubID* deviceHubID();
	::CORBA::Boolean hasNodeID(const ::STI::TNetwork::TDeviceID& devID);
	::CORBA::Boolean ping();
    ::CORBA::Boolean isConnectedTo(const ::STI::TNetwork::TDeviceHubID& hubID);
	void walk(::STI::TNetwork::TNodeWalker& root, const ::STI::TNetwork::TDeviceHubTrace& trace);

private:
	// Legacy binaries narrow stale naming entries outside their exception
	// handler. Keep the base type in the IOR so this narrow stays local.
	// The derived skeleton still answers _is_a and registrationPolicy.
	const char* _mostDerivedRepoId() override {
		return STI::TNetwork::TDeviceHub::_PD_repoId;
	}

	const bool transient;
	std::mutex links;
	bool accepting = true;
	std::set<ID> publishing;
	std::set<ID> published;

	std::shared_ptr<STI::Network::LocalDeviceHub> localHub;
};

} //TNetwork
} //STI


#endif

