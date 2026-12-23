#include "TDeviceHub_i.h"

#include <sti/network/HubID.h>
#include <sti/device/DeviceID.h>

#include "RemoteDevice.h"
#include "RemoteDeviceHub.h"
#include "NetworkDeviceHubWrapper.h"
#include "NetworkConvert.h"
#include "convert/Convert_HubNodeWalker.h"
#include "generated/orbTypes.h"

using STI::Network::RemoteDeviceHub;
using STI::Network::RemoteDevice;
using STI::TNetwork::TDeviceHub_i;
using STI::TNetwork::TDeviceHubID;
using STI::TNetwork::TDeviceHubTrace;
using STI::TNetwork::TDeviceID;
using STI::Network::convert;


TDeviceHub_i::TDeviceHub_i(const std::shared_ptr<STI::Network::LocalDeviceHub>& hub, bool transient)
	: transient(transient), localHub(hub)
{
}

TDeviceHub_i::~TDeviceHub_i()
{
}

const char* TDeviceHub_i::_mostDerivedRepoId()
{
    return STI::TNetwork::TDeviceHub::_PD_repoId;
}

STI::TNetwork::THubPolicy* TDeviceHub_i::registrationPolicy()
{
	THubPolicy_var result = new THubPolicy;
	result->lifetime = transient ? Transient : Persistent;
	result->incarnationID = localHub->incarnationID().c_str();
	return result._retn();
}

void TDeviceHub_i::acceptLinks(bool enabled)
{
	std::lock_guard lock(links);
	accepting = enabled;
}

TDeviceHub_i::Peer TDeviceHub_i::snapshot(const ID& id)
{
	Peer current;
	localHub->getHub(id, current);
	return current;
}

// The shared proxy is the generation token. Never hold links during RPC.
bool TDeviceHub_i::install(const ID& id, const Peer& expected, const Peer& candidate)
{
	std::lock_guard lock(links);
	if (!accepting || publishing.count(id)) return false;
	// Local connects also write the hub map without taking links. Compare
	// and replace under the map lock so a concurrent local add always wins.
	const bool changed = candidate ? localHub->addHubIfCurrent(id, expected, candidate)
	                               : localHub->removeHubIfCurrent(id, expected);
	if (changed && candidate != expected) published.erase(id);
	return changed;
}

bool TDeviceHub_i::publish(const ID& id, const Peer& expected, const std::function<bool()>& bind, bool initialOnly)
{
	// A target ID alone cannot authorize a bind. Local wrappers carry their
	// lifetime on the servant, while remote proxies cache the negotiated policy.
	if (auto remote = std::dynamic_pointer_cast<RemoteDeviceHub>(expected)) {
		if (!remote->permitsPublication()) return true;
	}
	else {
		auto local = std::dynamic_pointer_cast<STI::Network::NetworkDeviceHubWrapper>(expected);
		if (!local || local->servant().transient) return true;
	}

	{
		std::lock_guard lock(links);
		if (!accepting || snapshot(id) != expected) return true;
		if (initialOnly && published.count(id)) return true;
		if (!publishing.insert(id).second) return true;
	}
	struct Release {
		TDeviceHub_i& owner;
		const ID& id;
		~Release() {
			std::lock_guard lock(owner.links);
			owner.publishing.erase(id);
		}
	} release{*this, id};
	// Keep the generation reserved during the naming call, without holding links.
	// Skipped and failed binds must remain eligible on the next maintenance pass.
	if (!bind()) return false;
	std::lock_guard lock(links);
	published.insert(id);
	return true;
}

::CORBA::Boolean TDeviceHub_i::addHub(const TDeviceHubID& hubID, TDeviceHub_ptr hub)
{
	if (!localHub || CORBA::is_nil(hub)) return false;
	const auto id = convert<TDeviceHubID, ID>(hubID);
	auto previous = snapshot(id);
	TDeviceHub_var ref = STI::TNetwork::TDeviceHub::_duplicate(hub);
	auto candidate = std::make_shared<RemoteDeviceHub>(ref);
	if (!id.isValid() || candidate->getID() != id) return false;
	auto old = std::dynamic_pointer_cast<RemoteDeviceHub>(previous);
	if (previous && !old) {
		// A reciprocal wire add must preserve the local disconnect path.
		// Check the servant outside links and acknowledge only that generation.
		using STI::Network::NetworkDeviceHubWrapper;
		auto local = std::dynamic_pointer_cast<NetworkDeviceHubWrapper>(previous);
		TDeviceHub_var installed;
		if (!local || candidate->incarnationID() != local->servant().localHub->incarnationID() ||
			!NetworkDeviceHubWrapper::getTDeviceHubReference(local, installed) ||
			!installed->_is_equivalent(hub)) return false;
		std::lock_guard lock(links);
		return accepting && snapshot(id) == previous;
	}
	if (old && !old->sameInstance(*candidate) && old->ping()) {
		// Never let a late add overwrite an already live incarnation.
		return false;
	}
	return install(id, previous, candidate);
}

::CORBA::Boolean TDeviceHub_i::removeHub(const TDeviceHubID& hubID)
{
	// The wire request identifies no incarnation. Acknowledge an existing
	// link without removing a possible replacement. Refresh reaps stale
	// proxies, and local disconnects use NetworkDeviceHubWrapper directly.
	return snapshot(convert<TDeviceHubID, ID>(hubID)) != nullptr;
}

::CORBA::Boolean TDeviceHub_i::refreshNetwork(const TDeviceHubTrace& trace)
{
	bool success = false;
	if (localHub != 0) {

		success = localHub->refresh(
			convert<TDeviceHubTrace, STI::Network::HubTrace>(trace)
		);
	}
	return success;
}

::CORBA::Boolean TDeviceHub_i::distribute(const TDeviceID& devID, ::STI::TNetwork::TDevice_ptr node, 
	const TDeviceHubTrace& trace, const TDeviceHubID& first)
{
	bool success = false;
	std::shared_ptr<RemoteDevice> remoteDevice;

	//wrap the received TDevice reference in RemoteDevice
	if (!CORBA::is_nil(node)) {
		STI::TNetwork::TDevice_var node_var = STI::TNetwork::TDevice::_duplicate(node);
		remoteDevice = std::make_shared<RemoteDevice>(node_var);
	}

	if (localHub != 0 && remoteDevice != 0) {

		success = localHub->distribute(
			convert<TDeviceID, STI::Device::DeviceID>(devID),
			remoteDevice,
			convert<TDeviceHubTrace, STI::Network::HubTrace>(trace),
			convert<TDeviceHubID, STI::Network::HubID>(first)
		);
	}
	return success;
}

::CORBA::Boolean TDeviceHub_i::distributeNodes(const TDeviceHubID& targetHub)
{
	bool success = false;
	if (localHub != 0) {

		success = localHub->distributeNodes(
			convert<TDeviceHubID, STI::Network::HubID>(targetHub)
		);
	}
	return success;
}

::CORBA::Boolean TDeviceHub_i::redistributeNodes(const TDeviceHubTrace& trace)
{
	bool success = false;
	if (localHub != 0) {

		success = localHub->redistributeNodes(
			convert<TDeviceHubTrace, STI::Network::HubTrace>(trace)
		);
	}
	return success;
}

::CORBA::Boolean TDeviceHub_i::removeNode(const TDeviceID& devID, const TDeviceHubTrace& trace)
{
	bool success = false;
	if (localHub != 0) {
		
		success = localHub->removeNode(
			convert<TDeviceID, STI::Device::DeviceID>(devID),
			convert<TDeviceHubTrace, STI::Network::HubTrace>(trace)
			);
	}
	return success;
}

TDeviceHubID* TDeviceHub_i::deviceHubID()
{
	STI::TNetwork::TDeviceHubID_var tDeviceHub(new STI::TNetwork::TDeviceHubID);
	
	if (localHub != 0) {
		convert<STI::Network::HubID, TDeviceHubID>(localHub->getID(), tDeviceHub);
	}

	return tDeviceHub._retn();
}

::CORBA::Boolean TDeviceHub_i::hasNodeID(const ::STI::TNetwork::TDeviceID& devID)
{
	bool found = false;
	if (localHub != 0) {

		found = localHub->hasNodeID(
			convert<TDeviceID, STI::Device::DeviceID>(devID)
		);
	}
	return found;
}

::CORBA::Boolean TDeviceHub_i::ping()
{
	bool isAlive = false;
	if (localHub != 0) {
		isAlive = localHub->ping();
	}
	return isAlive;
}

::CORBA::Boolean TDeviceHub_i:: isConnectedTo(const ::STI::TNetwork::TDeviceHubID& hubID)
{
	bool connected = false;
	if (localHub != 0) {

		connected = localHub->isConnectedTo(
			convert<TDeviceHubID, STI::Network::HubID>(hubID)
		);
	}
	return connected;
}

void TDeviceHub_i::walk(::STI::TNetwork::TNodeWalker& root, const ::STI::TNetwork::TDeviceHubTrace& trace)
{
	if (localHub != 0) {

		//convert in values
		STI::Network::DeviceHub::HubNodeWalker nodeWalker;
		convert<STI::TNetwork::TNodeWalker, STI::Network::DeviceHub::HubNodeWalker>(root, nodeWalker);

		localHub->walk(
			nodeWalker,
			convert<TDeviceHubTrace, STI::Network::HubTrace>(trace)
		);
		
		//convert out values
		convert<STI::Network::DeviceHub::HubNodeWalker, STI::TNetwork::TNodeWalker>(nodeWalker, root);
	}
}


//distribute(...)
/*
This is a bit of a compromise.  Dynamic downcasting here because we need access
to the derived object's TDevice_i servant.  This is safe because any Device pointer
stored by this Hub is guaranteed to be a NetworkDevice (since it was added by
the NetworkDeviceHub, which always wraps adds Nodes in a NetworkDevice).

An alternative would have been to store and maintain a separate list of TDevice_i servant 
references somewhere (say in NetworkDeviceHub), indexed by the common DeviceID, and
then retreive the TDevice_i we need when a distribute() call arrives.  This is much
more fragile (lists must be synched...), and strains encapsulation.  Instead, we store each
TDevice_i inside a NetworkDevice that wraps the same Device being served by the 
TDevice_i, and the NetworkDevice is simply managed by the usual DeviceCollection.

So we sacrifice some OOP purity for practicality.
*/


