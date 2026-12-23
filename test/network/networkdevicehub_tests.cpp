#include <catch2/catch_test_macros.hpp>
#include "NetworkDeviceHubWrapper.h"
#include "RemoteDeviceHub.h"
#include "NetworkConvert.h"

#include <sti/LocalDevice.h>
#include <sti/LocalDeviceHub.h>
#include <sti/NetworkDeviceHub.h>
#include <sti/device/DeviceCollection.h>
#include <sti/network/HubID.h>
#include <sti/utils/Configuration.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <thread>

using STI::Device::DeviceCollection;
using STI::Device::DeviceID;
using STI::Device::LocalDevice;
using STI::Network::HubID;
using STI::Network::LocalDeviceHub;
using STI::Network::NetworkDeviceHub;
using STI::Utils::Configuration;

namespace {

class TempRoot {
public:
    explicit TempRoot(const std::string& name)
    {
        static std::atomic<unsigned> counter{0};
        auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path()
            / ("sti3_networkdevicehub_" + name + "_" + std::to_string(now) + "_" + std::to_string(counter++));
    }

    ~TempRoot()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }

    std::filesystem::path path;
};

Configuration makeDeviceConfig(const std::filesystem::path& root, const std::string& name)
{
    Configuration config;
    config.set("PersistenceManager", "root path", root.string());
    config.set("PersistenceManager", "device subdirectory", name);
    config.set("EngineManager", "Engine Count", 0);
    return config;
}

Configuration makeHubConfig()
{
    Configuration config;
    config.set("NetworkHub", "NameService", "127.0.0.1:9");
    config.set("NetworkHub", "SelfRebind", "false");
    config.set("NetworkHub", "EnablePrune", "false");
    config.set("omniORB", "clientConnectTimeOutPeriod", "50");
    return config;
}

class RefreshControlledDevice : public LocalDevice {
public:
    RefreshControlledDevice(const std::string& name, unsigned short module, const std::filesystem::path& root)
        : LocalDevice(name, "127.0.0.1", module, "root", makeDeviceConfig(root, name)) {}

    bool refresh() override
    {
        ++refreshCount;
        return alive;
    }

    bool alive = true;
    unsigned refreshCount = 0;
};

bool collectionContains(const std::shared_ptr<RefreshControlledDevice>& device, const DeviceID& id)
{
    std::shared_ptr<DeviceCollection> collection;
    device->getCollection(collection);
    return collection != nullptr && collection->contains(id);
}

} // namespace

TEST_CASE("NetworkDeviceHub topology-change cleanup removes stale remote device refs", "[networkdevicehub][network]")
{
    TempRoot root("topology_cleanup");

    auto localDevice = std::make_shared<RefreshControlledDevice>("LocalDevice", 1, root.path);
    auto staleDevice = std::make_shared<RefreshControlledDevice>("StaleRemoteDevice", 2, root.path);
    auto liveDevice = std::make_shared<RefreshControlledDevice>("LiveRemoteDevice", 3, root.path);

    auto staleHub = std::make_shared<LocalDeviceHub>(HubID("StaleHub", "127.0.0.1", 20));
    auto liveHub = std::make_shared<LocalDeviceHub>(HubID("LiveHub", "127.0.0.1", 30));
    NetworkDeviceHub networkHub(HubID("NetworkHub", "127.0.0.1", 10), makeHubConfig());

    localDevice->addPartner(staleDevice->getID());
    localDevice->addPartner(liveDevice->getID());

    REQUIRE(networkHub.addDevice(localDevice));
    REQUIRE(staleHub->addDevice(staleDevice));
    REQUIRE(networkHub.connect(staleHub));
    REQUIRE(collectionContains(localDevice, staleDevice->getID()));

    const auto staleRefreshCountAfterFirstConnect = staleDevice->refreshCount;
    staleDevice->alive = false;

    REQUIRE(liveHub->addDevice(liveDevice));
    REQUIRE(networkHub.connect(liveHub));

    CHECK_FALSE(collectionContains(localDevice, staleDevice->getID()));
    CHECK(collectionContains(localDevice, liveDevice->getID()));
    CHECK(staleDevice->refreshCount > staleRefreshCountAfterFirstConnect);

    networkHub.shutdown();
}

TEST_CASE("NetworkDeviceHub periodic maintenance does not refresh local devices", "[networkdevicehub][network][periodic]")
{
    TempRoot root("periodic");

    auto device = std::make_shared<RefreshControlledDevice>("PeriodicDevice", 4, root.path);
    NetworkDeviceHub networkHub(HubID("PeriodicHub", "127.0.0.1", 40), makeHubConfig());

    REQUIRE(networkHub.addDevice(device));
    const auto refreshCountAfterAdd = device->refreshCount;

    std::this_thread::sleep_for(std::chrono::milliseconds(6200));

    CHECK(device->refreshCount == refreshCountAfterAdd);

    networkHub.shutdown();
}

TEST_CASE("Hub policy follows the backing hub and stale generations cannot publish", "[networkdevicehub][network]")
{
    using namespace STI::Network;
    using namespace STI::TNetwork;
    auto config = makeHubConfig();
    config.set("omniORB", "endPoint", "giop:tcp:127.0.0.1:");
    NetworkDeviceHub owner(config);
    auto local = std::make_shared<LocalDeviceHub>(HubID("owner", "localhost", 1));
    auto links = std::make_shared<NetworkDeviceHubWrapper>(local);
    auto& servant = links->servant();
    THubPolicy_var policy = servant.registrationPolicy();
    THubPolicy_var repeat = servant.registrationPolicy();
    REQUIRE(policy->lifetime == Persistent);
    REQUIRE(std::string(policy->incarnationID.in()).size() == 36);
    REQUIRE(std::string(policy->incarnationID.in()) == repeat->incarnationID.in());

    const HubID id("peer", "localhost", 2);
    auto stable = std::make_shared<NetworkDeviceHubWrapper>(std::make_shared<LocalDeviceHub>(id));
    auto replacement = std::make_shared<NetworkDeviceHubWrapper>(std::make_shared<LocalDeviceHub>(id), true);
    THubPolicy_var first = stable->servant().registrationPolicy();
    THubPolicy_var next = replacement->servant().registrationPolicy();
    REQUIRE(next->lifetime == Transient);
    REQUIRE(std::string(first->incarnationID.in()) != next->incarnationID.in());
    REQUIRE(servant.install(id, {}, stable));
    int attempts = 0;
    auto retry = [&] { return ++attempts > 1; };
    REQUIRE_FALSE(servant.publish(id, stable, retry, true));
    REQUIRE(servant.publish(id, stable, retry, true));
    REQUIRE(servant.publish(id, stable, retry, true));
    REQUIRE(attempts == 2);
    // Explicit periodic renewal can still bind an already published generation.
    bool bound = false;
    REQUIRE(servant.publish(id, stable, [&] {
        bound = true;
        return !servant.install(id, stable, replacement);
    }));
    REQUIRE(bound);
    REQUIRE(servant.install(id, stable, replacement));
    REQUIRE_FALSE(servant.install(id, stable, {}));
    bound = false;
    REQUIRE(servant.publish(id, stable, [&] { bound = true; return true; }));
    REQUIRE_FALSE(bound);
    REQUIRE(servant.snapshot(id) == replacement);
    REQUIRE(servant.publish(id, replacement, [&] { bound = true; return true; }));
    REQUIRE_FALSE(bound);
    REQUIRE(servant.publish(id, replacement, retry, true));
    REQUIRE(attempts == 2);
    REQUIRE(servant.install(id, replacement, stable));
    REQUIRE(servant.publish(id, stable, retry, true));
    REQUIRE(attempts == 3);
    servant.acceptLinks(false);
    REQUIRE_FALSE(servant.install(id, stable, replacement));
}

TEST_CASE("A failed hub policy query cannot authorize legacy publication", "[networkdevicehub][network]")
{
    using namespace STI::Network;
    using namespace STI::TNetwork;
    struct FailingHub : TDeviceHub_i {
        using TDeviceHub_i::TDeviceHub_i;
        THubPolicy* registrationPolicy() override {
            if (fail) throw CORBA::TIMEOUT();
            return TDeviceHub_i::registrationPolicy();
        }
        bool fail = true;
    };
    auto config = makeHubConfig();
    config.set("omniORB", "endPoint", "giop:tcp:127.0.0.1:");
    NetworkDeviceHub owner(config);
    auto local = std::make_shared<LocalDeviceHub>(HubID("local", "localhost", 1));
    auto peer = std::make_shared<LocalDeviceHub>(HubID("peer", "localhost", 2));
    ServantHolder<FailingHub, TDeviceHub> holder(new FailingHub(peer, true));
    ORBManager::getInstance()->run();
    auto ref = holder.getRefVar();
    RemoteDeviceHub unknown(ref);
    REQUIRE(unknown.getID() == peer->getID());
    REQUIRE(unknown.policy() == RemoteDeviceHub::Policy::Unknown);
    REQUIRE_FALSE(unknown.permitsPublication());
    NetworkDeviceHubWrapper wrapper(local);
    auto wrong = convert<HubID, TDeviceHubID>(local->getID());
    REQUIRE_FALSE(wrapper.servant().addHub(wrong, ref));
    holder.get()->fail = false;
    RemoteDeviceHub retry(ref);
    REQUIRE(retry.policy() == RemoteDeviceHub::Policy::Transient);
    REQUIRE_FALSE(retry.permitsPublication());
    auto id = convert<HubID, TDeviceHubID>(peer->getID());
    REQUIRE(wrapper.servant().addHub(id, ref));
    auto current = wrapper.servant().snapshot(peer->getID());
    REQUIRE(wrapper.servant().removeHub(id));
    REQUIRE(wrapper.servant().snapshot(peer->getID()) == current);
    REQUIRE_FALSE(unknown.sameInstance(retry));
    REQUIRE(retry.sameInstance(RemoteDeviceHub(ref)));
}

TEST_CASE("Configured hub checks the installed peer when naming is unavailable", "[networkdevicehub][network]")
{
    using namespace STI::Network;
    auto config = makeHubConfig();
    config.set("omniORB", "endPoint", "giop:tcp:127.0.0.1:");
    const HubID home("publisher", "localhost", 1), id("configured", "localhost", 2);
    NetworkDeviceHub publisher(home, config);
    publisher.addTargetHub(id);
    auto observer = std::make_shared<LocalDeviceHub>(HubID("observer", "localhost", 3));
    REQUIRE(publisher.connect(observer));
    std::shared_ptr<DeviceHub> host;
    REQUIRE(observer->getHub(home, host));

    auto peer = std::make_shared<LocalDeviceHub>(id);
    auto wrapper = std::make_shared<NetworkDeviceHubWrapper>(peer);
    STI::TNetwork::TDeviceHub_var ref;
    REQUIRE(NetworkDeviceHubWrapper::getTDeviceHubReference(wrapper, ref));
    ORBManager::getInstance()->run();
    REQUIRE(peer->addHub(home, host));
    REQUIRE(host->addHub(id, std::make_shared<RemoteDeviceHub>(ref)));

    // run(false) performs the maintenance pass synchronously against an offline root.
    publisher.run(false);
    REQUIRE(host->isConnectedTo(id));
    REQUIRE(peer->removeHub(home));
    publisher.run(false);
    CHECK_FALSE(host->isConnectedTo(id));
    publisher.shutdown();
}

TEST_CASE("Local disconnect removes only the calling peer", "[networkdevicehub][network]")
{
    using namespace STI::Network;
    const HubID home("publisher", "localhost", 1), id("peer", "localhost", 2);
    auto retired = std::make_shared<LocalDeviceHub>(id);
    auto current = std::make_shared<LocalDeviceHub>(id);

    SECTION("network publisher with wrapped local peers")
    {
        auto config = makeHubConfig();
        config.set("omniORB", "endPoint", "giop:tcp:127.0.0.1:");
        NetworkDeviceHub publisher(home, config);
        REQUIRE(publisher.connect(retired));
        std::shared_ptr<DeviceHub> host;
        REQUIRE(retired->getHub(home, host));
        REQUIRE(publisher.connect(current));
        REQUIRE(host->isConnectedTo(id));
        REQUIRE(current->isConnectedTo(home));

        SECTION("retired peer disconnects first")
        {
            retired->disconnect(home);
            CHECK_FALSE(retired->isConnectedTo(home));
            CHECK(host->isConnectedTo(id));
            CHECK(current->isConnectedTo(home));
        }
        SECTION("current peer disconnects first")
        {
            current->disconnect(home);
            CHECK_FALSE(host->isConnectedTo(id));
            CHECK_FALSE(current->isConnectedTo(home));
        }
    }

    SECTION("unwrapped local peers")
    {
        auto host = std::make_shared<LocalDeviceHub>(home);
        REQUIRE(LocalDeviceHub::connect(host, retired));
        REQUIRE(LocalDeviceHub::connect(host, current));
        retired->disconnect(home);
        std::shared_ptr<DeviceHub> installed;
        CHECK_FALSE(retired->isConnectedTo(home));
        CHECK(host->getHub(id, installed));
        CHECK(installed == current);
        CHECK(current->isConnectedTo(home));
        current->disconnect(home);
        CHECK_FALSE(host->isConnectedTo(id));
        CHECK_FALSE(current->isConnectedTo(home));
    }
}

TEST_CASE("Delayed disconnect reply preserves the installed replacement", "[networkdevicehub][network]")
{
    using namespace STI::Network;
    struct RetiringHub : LocalDeviceHub {
        using LocalDeviceHub::LocalDeviceHub;
        std::function<void()> beforeReply;

        bool removeHubFrom(const DeviceHub& caller) override
        {
            const bool removed = LocalDeviceHub::removeHubFrom(caller);
            beforeReply();
            return removed;
        }
    };
    const HubID home("host", "localhost", 1), id("peer", "localhost", 2);
    auto host = std::make_shared<LocalDeviceHub>(home);
    auto retired = std::make_shared<RetiringHub>(id);
    auto replacement = std::make_shared<LocalDeviceHub>(id);
    REQUIRE(LocalDeviceHub::connect(host, retired));
    std::shared_ptr<DeviceHub> installed;
    retired->beforeReply = [&] {
        REQUIRE(LocalDeviceHub::connect(host, replacement));
        REQUIRE(host->getHub(id, installed));
        REQUIRE(installed == replacement);
    };
    host->disconnect(id);
    CHECK(host->getHub(id, installed));
    CHECK(installed == replacement);
    CHECK(replacement->isConnectedTo(home));
    host->disconnect(id);
    CHECK_FALSE(host->isConnectedTo(id));
    CHECK_FALSE(replacement->isConnectedTo(home));
}

TEST_CASE("Delayed wire disconnect preserves a local replacement until local disconnect", "[networkdevicehub][network]")
{
    using namespace STI::Network;
    using namespace STI::TNetwork;
    auto config = makeHubConfig();
    config.set("omniORB", "endPoint", "giop:tcp:127.0.0.1:");
    NetworkDeviceHub owner(config);
    const HubID home("host", "localhost", 1), id("peer", "localhost", 2);
    auto local = std::make_shared<LocalDeviceHub>(home);
    auto host = std::make_shared<NetworkDeviceHubWrapper>(local);
    TDeviceHub_var receiver;
    REQUIRE(NetworkDeviceHubWrapper::getTDeviceHubReference(host, receiver));
    ORBManager::getInstance()->run();
    auto wireID = convert<HubID, TDeviceHubID>(id);
    REQUIRE_FALSE(receiver->removeHub(wireID));
    {
        auto retired = std::make_shared<NetworkDeviceHubWrapper>(std::make_shared<LocalDeviceHub>(id));
        TDeviceHub_var ref;
        REQUIRE(NetworkDeviceHubWrapper::getTDeviceHubReference(retired, ref));
        REQUIRE(receiver->addHub(wireID, ref));
    }

    auto peer = std::make_shared<LocalDeviceHub>(id);
    auto replacement = std::make_shared<NetworkDeviceHubWrapper>(peer);
    REQUIRE(LocalDeviceHub::connect(host, replacement));
    REQUIRE(host->servant().snapshot(id) == replacement);
    REQUIRE(receiver->removeHub(wireID));
    REQUIRE(host->servant().snapshot(id) == replacement);
    REQUIRE(peer->isConnectedTo(home));

    peer->disconnect(home);
    REQUIRE_FALSE(local->isConnectedTo(id));
    REQUIRE_FALSE(peer->isConnectedTo(home));
}

TEST_CASE("Wire registration preserves the installed local peer", "[networkdevicehub][network]")
{
    using namespace STI::Network;
    using namespace STI::TNetwork;
    auto config = makeHubConfig();
    config.set("omniORB", "endPoint", "giop:tcp:127.0.0.1:");
    NetworkDeviceHub owner(config);
    const HubID home("host", "localhost", 1), id("peer", "localhost", 2);
    auto local = std::make_shared<LocalDeviceHub>(home);
    auto host = std::make_shared<NetworkDeviceHubWrapper>(local);
    TDeviceHub_var receiver;
    REQUIRE(NetworkDeviceHubWrapper::getTDeviceHubReference(host, receiver));
    ORBManager::getInstance()->run();
    auto wireID = convert<HubID, TDeviceHubID>(id);
    auto peer = std::make_shared<LocalDeviceHub>(id);
    auto replacement = std::make_shared<NetworkDeviceHubWrapper>(peer);

    SECTION("reciprocal registration keeps local disconnect symmetric")
    {
        REQUIRE(LocalDeviceHub::connect(host, replacement));
        TDeviceHub_var current;
        REQUIRE(NetworkDeviceHubWrapper::getTDeviceHubReference(replacement, current));
        REQUIRE(receiver->addHub(wireID, current));
    }
    SECTION("a late add from the previous incarnation is rejected")
    {
        auto retired = std::make_shared<NetworkDeviceHubWrapper>(std::make_shared<LocalDeviceHub>(id));
        TDeviceHub_var oldRef;
        REQUIRE(NetworkDeviceHubWrapper::getTDeviceHubReference(retired, oldRef));
        REQUIRE(receiver->addHub(wireID, oldRef));
        REQUIRE(LocalDeviceHub::connect(host, replacement));
        REQUIRE(host->servant().snapshot(id) == replacement);
        REQUIRE_FALSE(receiver->addHub(wireID, oldRef));
    }
    SECTION("a local connection made during policy discovery wins")
    {
        struct ConnectingHub : TDeviceHub_i {
            using TDeviceHub_i::TDeviceHub_i;
            std::function<void()> connect;
            THubPolicy* registrationPolicy() override {
                connect();
                return TDeviceHub_i::registrationPolicy();
            }
        };
        ServantHolder<ConnectingHub, TDeviceHub> incoming(new ConnectingHub(std::make_shared<LocalDeviceHub>(id)));
        incoming.get()->connect = [&] { LocalDeviceHub::connect(host, replacement); };
        REQUIRE_FALSE(receiver->addHub(wireID, incoming.getRefVar()));
    }
    REQUIRE(host->servant().snapshot(id) == replacement);
    REQUIRE(peer->isConnectedTo(home));

    peer->disconnect(home);
    REQUIRE_FALSE(local->isConnectedTo(id));
    REQUIRE_FALSE(peer->isConnectedTo(home));
}

TEST_CASE("Crossed hub adds exchange devices and retry incomplete deliveries", "[networkdevicehub][network]")
{
    using namespace STI::Network;
    using namespace STI::TNetwork;
    struct Receiver : TDeviceHub_i {
        using TDeviceHub_i::TDeviceHub_i;
        TDeviceHub_var self;
        int requests = 0;
        int deliveries = 0;
        bool timeout = false;

        CORBA::Boolean addHub(const TDeviceHubID& id, TDeviceHub_ptr sender) override {
            TDeviceHubID_var mine = deviceHubID();
            return TDeviceHub_i::addHub(id, sender) && sender->addHub(mine, self);
        }
        CORBA::Boolean distributeNodes(const TDeviceHubID& id) override {
            ++requests;
            return TDeviceHub_i::distributeNodes(id);
        }
        CORBA::Boolean distribute(const TDeviceID&, TDevice_ptr, const TDeviceHubTrace&,
            const TDeviceHubID&) override {
            if (++deliveries == 1 && timeout) throw CORBA::TIMEOUT();
            return true;
        }
    };

    TempRoot root("crossed");
    auto config = makeHubConfig();
    config.set("omniORB", "endPoint", "giop:tcp:127.0.0.1:");
    NetworkDeviceHub owner(config);
    auto local = std::make_shared<LocalDeviceHub>(HubID("sender", "localhost", 1));
    auto sender = std::make_shared<NetworkDeviceHubWrapper>(local);
    auto device = std::make_shared<RefreshControlledDevice>("offered", 3, root.path);
    REQUIRE(sender->addNode(device->getID(), device));
    const HubID id("receiver", "localhost", 2);
    auto receiver = std::make_shared<LocalDeviceHub>(id);
    ServantHolder<Receiver, TDeviceHub> holder(new Receiver(receiver));
    ORBManager::getInstance()->run();
    holder.get()->self = holder.getRefVar();
    auto candidate = std::make_shared<RemoteDeviceHub>(holder.getRefVar());
    auto& links = sender->servant();
    auto previous = links.snapshot(id);
    REQUIRE_FALSE(previous);
    REQUIRE(candidate->addHub(local->getID(), sender));
    auto installed = std::dynamic_pointer_cast<RemoteDeviceHub>(links.snapshot(id));
    REQUIRE(installed);
    REQUIRE(installed != candidate);
    REQUIRE_FALSE(installed->exchanged());

    SECTION("the reciprocal proxy wins installation") {
        REQUIRE(sender->exchangeNodes(previous, candidate));
        CHECK(holder.get()->requests == 1);
        CHECK(holder.get()->deliveries == 1);
    }
    SECTION("a failed first delivery remains pending on the same proxy") {
        holder.get()->timeout = true;
        REQUIRE_FALSE(sender->exchangeNodes(previous, candidate));
        REQUIRE_FALSE(installed->exchanged());
        REQUIRE(sender->exchangeNodes(installed, installed));
        CHECK(holder.get()->requests == 2);
        CHECK(holder.get()->deliveries == 2);
    }
    SECTION("an intervening replacement is never credited for the stale exchange") {
        auto other = std::make_shared<LocalDeviceHub>(id);
        ServantHolder<Receiver, TDeviceHub> replacement(new Receiver(other));
        auto current = std::make_shared<RemoteDeviceHub>(replacement.getRefVar());
        REQUIRE(links.install(id, installed, current));
        REQUIRE_FALSE(sender->exchangeNodes(previous, candidate));
        REQUIRE_FALSE(current->exchanged());
        REQUIRE(links.snapshot(id) == current);
        REQUIRE(holder.get()->requests == 0);
        return;
    }
    CHECK(links.snapshot(id) == installed);
    CHECK(installed->exchanged());
}

TEST_CASE("Public reconnect preserves the backing hub incarnation", "[networkdevicehub][network]")
{
    using namespace STI::Network;
    using namespace STI::TNetwork;
    auto config = makeHubConfig();
    config.set("omniORB", "endPoint", "giop:tcp:127.0.0.1:");
    NetworkDeviceHub host(HubID("host", "localhost", 1), config);
    ORBManager::getInstance()->run();

    auto incarnation = [](const std::shared_ptr<DeviceHub>& hub) {
        TDeviceHub_var ref;
        REQUIRE(NetworkDeviceHubWrapper::getTDeviceHubReference(hub, ref));
        TDeviceHubWithPolicy_var extended = TDeviceHubWithPolicy::_narrow(ref);
        REQUIRE_FALSE(CORBA::is_nil(extended));
        THubPolicy_var policy = extended->registrationPolicy();
        return std::string(policy->incarnationID.in());
    };
    const HubID id("peer", "localhost", 2);
    auto connectAndRead = [&](const std::shared_ptr<LocalDeviceHub>& peer) {
        REQUIRE(host.connect(peer));
        std::shared_ptr<DeviceHub> hostLink, peerLink;
        REQUIRE(peer->getHub(host.getID(), hostLink));
        auto& backing = dynamic_cast<const LocalDeviceHub&>(hostLink->localIdentity());
        REQUIRE(backing.getHub(id, peerLink));
        REQUIRE(&peerLink->localIdentity() == peer.get());
        auto ids = std::make_pair(incarnation(hostLink), incarnation(peerLink));
        peer->disconnect(host.getID());
        return ids;
    };

    auto peer = std::make_shared<LocalDeviceHub>(id);
    const auto first = connectAndRead(peer);
    CHECK(connectAndRead(peer) == first);
    const auto rebuilt = connectAndRead(std::make_shared<LocalDeviceHub>(id));
    CHECK(rebuilt.first == first.first);
    CHECK(rebuilt.second != first.second);
    host.shutdown();
}
