#include "test_util.hpp"
#include "network/session/GameplayRules.hpp"
#include "protocol/Packets.hpp"
#include "world/inventory/Inventory.hpp"
#include "world/level/block/BlockCatalog.hpp"
#include <cmath>

using namespace perlite;
namespace proto = perlite::proto2259;

int main(int argc, char** argv) {
    using namespace gameplay;
    CHECK(SprintIntent(false,true,false,false,true));
    CHECK(SprintIntent(true,false,false,false,true));
    CHECK(!SprintIntent(true,false,true,true,true));
    CHECK(!SprintIntent(true,false,false,false,false));
    CHECK(CanSprint(7,0,false,false,false));
    CHECK(!CanSprint(6,0,false,false,false));
    CHECK(!CanSprint(20,0,true,false,false));
    CHECK(!CanSprint(20,0,false,true,false));
    CHECK(CanSprint(20,0,false,true,true));
    CHECK(CanSprint(0,1,false,false,false));
    CHECK(std::abs(MovementSpeed(false,0,0)-0.1f)<1e-6f);
    CHECK(std::abs(MovementSpeed(true,0,0)-0.13f)<1e-6f);
    CHECK(std::abs(MovementSpeed(true,1,1)-0.1326f)<1e-6f);
    CHECK(MovementSpeed(true,0,10)==0);
    CHECK(std::abs(ArmorDamageMultiplier(20)-0.2f)<1e-6f);
    CHECK(std::abs(ArmorDamageMultiplier(10)-0.6f)<1e-6f);
    CHECK(std::abs(ArmorDamageMultiplier(20,4)-0.68f)<1e-6f);
    CHECK(ArmorDamageMultiplier(0)==1.0f);
    CHECK(std::abs(ProtectionDamageMultiplier(16)-0.36f)<1e-6f);
    CHECK(std::abs(ProtectionDamageMultiplier(24)-0.2f)<1e-6f);
    CHECK(!MaceSmash(1.49f,false,false));
    CHECK(MaceSmash(1.5f,false,false));
    CHECK(!MaceSmash(10.0f,true,false));
    CHECK(!MaceSmash(10.0f,false,true));
    CHECK(MaceSmashBonus(3.0f,0)==12.0f);
    CHECK(MaceSmashBonus(8.0f,0)==22.0f);
    CHECK(MaceSmashBonus(10.0f,5)==49.0f);
    const auto floor=[](int y){return y==-60;};
    CHECK(ItemLanding(-57.5,-62.0,floor)==-59.0);
    CHECK(ItemLanding(-59.0,-59.04,floor)==-59.0);
    CHECK(!ItemLanding(-57.0,-57.1,floor));
    CHECK(!ItemLanding(-60.0,-59.0,floor));

    // Wire order and width are observable independently of the generated decoder.
    proto::TakeItemEntityPacket take;
    take.itemRuntimeId = (uint64_t{1}<<40)+7;
    take.takerRuntimeId = (uint64_t{1}<<35)+2;
    std::vector<uint8_t> wire;
    CHECK(net::EncodeChecked(take,wire));
    const std::vector<uint8_t> expected{0x87,0x80,0x80,0x80,0x80,0x20,0x82,0x80,0x80,0x80,0x80,0x01};
    CHECK(wire==expected);
    net::ReadStream readTake(wire.data(),wire.size());
    proto::TakeItemEntityPacket decodedTake;
    CHECK(Read(readTake,decodedTake)&&readTake.remaining()==0);
    CHECK(decodedTake.itemRuntimeId==take.itemRuntimeId&&decodedTake.takerRuntimeId==take.takerRuntimeId);

    // The protocol-2259 input packet supports all three optional payloads at once.
    proto::PlayerAuthInputPacket input;
    input.position={0.5f,64.62f,0.5f};
    input.inputData={proto::InputData::StartSprinting,proto::InputData::ItemInteract,
        proto::InputData::BlockAction,proto::InputData::ItemStackRequest};
    input.transaction.emplace();
    input.transaction->data.actionType=proto::TransactionUseItemActionType::BreakBlock;
    input.transaction->data.blockPosition={1,-60,-2};
    input.transaction->data.hotbarSlot=3;
    input.blockAction=std::vector<proto::PlayerAuthInputPacketBlockActionEntry>{
        {proto::Action::PredictBreak,{1,-60,-2},1}};
    input.itemStackRequest.emplace();
    input.itemStackRequest->requestId=-17;
    proto::ItemStackRequestActionsEntry drop;
    drop.typeId=proto::ItemStackRequestActionsEntryTypeId::Drop;
    drop.legacyTypeId=static_cast<uint8_t>(drop.typeId);
    drop.count=4;
    drop.source.slotType.containerId=proto::ContainerSlotType::Hotbar;
    drop.source.slot=3;
    drop.source.stackId=19;
    input.itemStackRequest->actions.push_back(drop);
    wire.clear();
    CHECK(net::EncodeChecked(input,wire));
    net::ReadStream readInput(wire.data(),wire.size());
    proto::PlayerAuthInputPacket decoded;
    CHECK(Read(readInput,decoded)&&readInput.remaining()==0);
    CHECK(decoded.inputData==input.inputData);
    CHECK(decoded.transaction&&decoded.transaction->data.actionType==proto::TransactionUseItemActionType::BreakBlock);
    CHECK(decoded.transaction&&decoded.transaction->data.blockPosition.y==-60&&decoded.transaction->data.hotbarSlot==3);
    CHECK(decoded.blockAction&&decoded.blockAction->size()==1&&decoded.blockAction->front().action==proto::Action::PredictBreak);
    CHECK(decoded.itemStackRequest&&decoded.itemStackRequest->requestId==-17);
    CHECK(decoded.itemStackRequest&&decoded.itemStackRequest->actions.size()==1&&decoded.itemStackRequest->actions.front().count==4);
    if(wire.size()>1) {
        net::ReadStream truncated(wire.data(),wire.size()-1);
        proto::PlayerAuthInputPacket rejected;
        CHECK(!Read(truncated,rejected));
    }
    if(argc!=2) return 1;
    const std::string data=argv[1];
    auto& catalog=BlockCatalog::Instance();
    std::string error;
    if(!catalog.Load(data+"/blocks/block_states.json",data+"/blocks/block_destroy.tsv",error,data+"/items/extra_items.txt")) {
        std::fprintf(stderr,"%s\n",error.c_str()); return 1;
    }
    const auto* stone=catalog.ItemByName("minecraft:stone");
    CHECK(stone!=nullptr);
    if(!stone)return 1;
    PlayerInventory inv;
    const auto id=stone->networkId;
    for(auto& slot:inv.main) slot=inv.MakeStack(id,64);
    inv.main[0].count=62;
    const auto incoming=inv.MakeStack(id,5);
    CHECK(inv.Give(incoming)==3);
    CHECK(inv.main[0].count==64);
    CHECK(inv.Give(incoming)==5);
    // Consuming a placed block and picking up the same material change counts,
    // not the identity of the surviving stack. Pipelined uses may quote an old count.
    PlayerInventory held;
    held.main[0] = held.MakeStack(id, 5);
    const int32_t stableId = held.main[0].stackId;
    auto snapshot = ToWire(held.Held());
    for (int count = 4; count >= 1; --count) {
        CHECK(held.MatchesHeld(snapshot));
        CHECK(held.TakeHeld(1));
        CHECK(held.Held().count == count && held.Held().stackId == stableId);
    }
    CHECK(held.Give(id, 2) == 0);
    CHECK(held.Held().count == 3 && held.Held().stackId == stableId);
    auto stale = snapshot; stale.stackId = stableId + 500;
    CHECK(!held.MatchesHeld(stale));
    auto wrong = snapshot; wrong.metadata = 1234;
    CHECK(!held.MatchesHeld(wrong));
    CHECK(!held.TakeHeld(4));
    CHECK(held.Held().count == 3);
    held.offActive = true;
    CHECK(!held.MatchesHeld(snapshot));
    CHECK(!held.TakeHeld(1));
    CHECK(held.main[0].count == 3);
    held.offhand = held.MakeStack(id, 2);
    const int32_t offId = held.offhand.stackId;
    CHECK(held.TakeHeld(1));
    CHECK(held.offhand.count == 1 && held.offhand.stackId == offId);
    CHECK(held.main[0].count == 3);
    proto::InventorySlotPacket update;
    update.windowId = proto::WindowIDVarint::Offhand;
    update.slot = 0;
    update.container.emplace().containerId = proto::ContainerSlotType::Offhand;
    update.item = ToWire(held.offhand);
    wire.clear(); CHECK(net::EncodeChecked(update, wire));
    net::ReadStream slotRead(wire.data(), wire.size());
    proto::InventorySlotPacket got;
    CHECK(Read(slotRead, got) && slotRead.remaining() == 0);
    CHECK(got.windowId == proto::WindowIDVarint::Offhand && got.slot == 0 && got.item.stackId == offId && got.item.count == 1);
    CHECK(held.TakeHeld(1) && held.offhand.Empty());
    CHECK(ToWire(held.offhand).networkId == 0 && !ToWire(held.offhand).stackId);
    held.offActive = false;
    CHECK(held.TakeHeld(3) && held.Held().Empty());
    CHECK(!held.MatchesHeld(snapshot));
    // Placement aliases are independent of ItemV4's network block hash.
    for (const auto& pair : {std::pair{"wheat_seeds","wheat"}, {"beetroot_seeds","beetroot"},
            {"carrot","carrots"}, {"potato","potatoes"}, {"melon_seeds","melon_stem"},
            {"pumpkin_seeds","pumpkin_stem"}, {"torchflower_seeds","torchflower_crop"},
            {"pitcher_pod","pitcher_crop"}, {"sweet_berries","sweet_berry_bush"},
            {"redstone","redstone_wire"}, {"sugar_cane","reeds"}, {"string","trip_wire"},
            {"repeater","unpowered_repeater"}, {"comparator","unpowered_comparator"},
            {"cocoa_beans","cocoa"}, {"oak_sign","standing_sign"}, {"dark_oak_sign","darkoak_standing_sign"}}) {
        CatalogItem item;
        item.name = std::string("minecraft:") + pair.first; item.block = false;
        const auto placed = catalog.PlacementBlockForItem(item, 0);
        CHECK(placed != BlockRegistry::kAir);
        CHECK(BlockRegistry::Instance().Name(placed) == std::string("minecraft:") + pair.second);
        CHECK(catalog.KnownHash(BlockRegistry::Instance().Hash(placed)));
    }
    CHECK(catalog.PlacementBlockForItem(*stone, 0) != BlockRegistry::kAir);
    CatalogItem invalid; invalid.name = "minecraft:wheat"; invalid.blockHash = stone->blockHash;
    CHECK(catalog.PlacementBlockForItem(invalid, 0) == BlockRegistry::kAir);
    invalid.name = "minecraft:beetroot";
    CHECK(catalog.PlacementBlockForItem(invalid, 0) == BlockRegistry::kAir);
    invalid.name = "minecraft:unknown_item"; invalid.blockHash = 1234567;
    CHECK(catalog.PlacementBlockForItem(invalid, 0) == BlockRegistry::kAir);
    // A stale destination must not partially commit a move or an earlier drop.
    PlayerInventory slots;
    slots.main[0] = slots.MakeStack(id, 5);
    slots.main[1] = slots.MakeStack(id, 3);
    proto::ItemStackRequest req;
    req.requestId = -123;
    proto::ItemStackRequestActionsEntry move;
    move.typeId = proto::ItemStackRequestActionsEntryTypeId::Place;
    move.count = 2;
    move.source.slotType.containerId = proto::ContainerSlotType::Hotbar;
    move.source.slot = 0; move.source.stackId = slots.main[0].stackId;
    move.destination.slotType.containerId = proto::ContainerSlotType::Hotbar;
    move.destination.slot = 1; move.destination.stackId = slots.main[1].stackId + 100;
    req.actions = {move};
    CHECK(!ApplyStackRequest(slots, req, false).ok);
    CHECK(slots.main[0].count == 5 && slots.main[1].count == 3);
    auto dropAction = drop;
    dropAction.source.slot = 0; dropAction.source.stackId = slots.main[0].stackId; dropAction.count = 1;
    req.actions = {dropAction, move};
    CHECK(!ApplyStackRequest(slots, req, false).ok);
    CHECK(slots.main[0].count == 5 && slots.main[1].count == 3);
    req.actions = {dropAction};
    auto dropped = ApplyStackRequest(slots, req, false);
    CHECK(dropped.ok && dropped.explicitDrops == 1 && dropped.dropped.size() == 1);
    CHECK(dropped.dropped[0].count == 1 && slots.main[0].count == 4 && slots.main[1].count == 3);
    move.source.stackId = slots.main[0].stackId;
    move.destination.stackId = slots.main[1].stackId;
    req.actions = {move};
    CHECK(ApplyStackRequest(slots, req, false).ok);
    CHECK(slots.main[0].count == 2 && slots.main[1].count == 5);
    std::printf("Gameplay rules, pickup capacity and packet tests: %d failures\n",g_failed);
    return g_failed?1:0;
}
