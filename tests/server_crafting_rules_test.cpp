#include "test_util.hpp"
#include "world/crafting/Recipes.hpp"
#include "world/inventory/Inventory.hpp"
#include "world/level/block/BlockCatalog.hpp"
#include <algorithm>
#include <string>
#include <vector>

using namespace perlite;
namespace p = perlite::proto2259;
using C = p::ContainerSlotType;
using A = p::ItemStackRequestActionsEntryTypeId;
using Entry = p::ItemStackRequestActionsEntry;

static int16_t Id(const char* name) {
    const auto* item = BlockCatalog::Instance().ItemByName(std::string("minecraft:") + name);
    CHECK(item != nullptr);
    return item ? item->networkId : 0;
}
static const CraftRecipe* Recipe(const char* name) {
    const std::string identifier = std::string("minecraft:") + name;
    const auto& all = Recipes::Instance().Crafting();
    const auto it = std::ranges::find_if(all, [&](const CraftRecipe& r) { return r.identifier == identifier; });
    CHECK(it != all.end());
    return it == all.end() ? nullptr : &*it;
}
static Entry Move(A kind, C src, int slot, int count, C dst = C::HotbarAndInventory, int dstSlot = 0) {
    Entry a;
    a.typeId = kind;
    a.count = static_cast<uint8_t>(count);
    a.source.slotType.containerId = src;
    a.source.slot = static_cast<uint8_t>(slot);
    a.destination.slotType.containerId = dst;
    a.destination.slot = static_cast<uint8_t>(dstSlot);
    return a;
}
static Entry Craft(const CraftRecipe& recipe, int times = 1, bool automatic = false) {
    Entry a;
    a.typeId = automatic ? A::CraftRecipeAuto : A::CraftRecipe;
    a.recipeNetworkId = recipe.netId;
    a.timesCrafted = static_cast<uint8_t>(times);
    return a;
}
static RequestResult Apply(PlayerInventory& inv, std::vector<Entry> actions, bool creative = false) {
    p::ItemStackRequest r;
    r.requestId = -10;
    r.actions = std::move(actions);
    return ApplyStackRequest(inv, r, creative);
}
static void ManualAndAutoCrafting() {
    const CraftRecipe* recipe = Recipe("andesite");
    if (!recipe) return;
    CHECK(!recipe->shaped && recipe->outputCount == 2 && recipe->input.size() == 2);
    PlayerInventory inv;
    inv.craft[28] = inv.MakeStack(Id("diorite"), 3);
    inv.craft[31] = inv.MakeStack(Id("cobblestone"), 3);
    inv.craft[29] = inv.MakeStack(Id("dirt"), 1);
    const auto take = Move(A::Take, C::CraftingOutput, 50, 4);
    const std::vector<Entry> actions{Craft(*recipe, 2), Move(A::Consume, C::CraftingInput, 28, 2),
        Move(A::Consume, C::CraftingInput, 31, 2), take};
    CHECK(!Apply(inv, actions).ok);
    CHECK(inv.craft[28].count == 3 && inv.craft[31].count == 3 && inv.craft[29].count == 1 && inv.main[0].Empty());
    inv.craft[29] = {};
    auto wrongOutput = actions;
    wrongOutput.back().source.slotType.containerId = C::CreativeOutput;
    CHECK(!Apply(inv, wrongOutput).ok);
    CHECK(inv.craft[28].count == 3 && inv.main[0].Empty());
    wrongOutput.back().source.slotType.containerId = C::SmithingTableResult;
    CHECK(!Apply(inv, wrongOutput).ok);
    CHECK(Apply(inv, actions).ok);
    CHECK(inv.craft[28].count == 1 && inv.craft[31].count == 1);
    CHECK(inv.main[0].networkId == Id("andesite") && inv.main[0].count == 4);
    // Auto crafting may draw ingredients straight from the inventory.
    inv.craft = {};
    inv.main[1] = inv.MakeStack(Id("diorite"), 2);
    inv.main[2] = inv.MakeStack(Id("cobblestone"), 2);
    CHECK(Apply(inv, {Craft(*recipe, 2, true), Move(A::Consume, C::HotbarAndInventory, 1, 2),
        Move(A::Consume, C::HotbarAndInventory, 2, 2), take}).ok);
    CHECK(inv.main[0].count == 8 && inv.main[1].Empty() && inv.main[2].Empty());
}
static void RepeatedIngredients() {
    const auto* recipe = Recipe("mushroom_stew");
    if (!recipe) return;
    PlayerInventory inv;
    inv.craft[28] = inv.MakeStack(Id("red_mushroom"), 2);
    inv.craft[29] = inv.MakeStack(Id("bowl"), 1);
    const auto take = Move(A::Take, C::CraftingOutput, 50, 1);
    // Repeated tag ingredients occupy distinct grid slots in manual crafting.
    CHECK(!Apply(inv, {Craft(*recipe), Move(A::Consume, C::CraftingInput, 28, 2),
        Move(A::Consume, C::CraftingInput, 29, 1), take}).ok);
    CHECK(inv.craft[28].count == 2 && inv.craft[29].count == 1);
    inv.craft[30] = inv.MakeStack(Id("brown_mushroom"), 1);
    CHECK(Apply(inv, {Craft(*recipe), Move(A::Consume, C::CraftingInput, 28, 1),
        Move(A::Consume, C::CraftingInput, 29, 1), Move(A::Consume, C::CraftingInput, 30, 1), take}).ok);
    CHECK(inv.main[0].networkId == Id("mushroom_stew") && inv.craft[28].count == 1 && inv.craft[29].Empty() && inv.craft[30].Empty());
}
static void MineAndTotem() {
    PlayerInventory inv;
    inv.main[3] = inv.MakeStack(Id("iron_pickaxe"), 1);
    inv.main[3].damage = 41;
    const auto id = inv.main[3].stackId;
    Entry mine;
    mine.typeId = A::MineBlock;
    mine.hotbarSlot = 3;
    mine.predictedDurability = 1;
    mine.networkId = id - 1;
    auto result = Apply(inv, {mine});
    CHECK(result.ok && result.touched.size() == 1);
    CHECK(inv.main[3].damage == 41 && inv.main[3].stackId == id);
    auto response = MakeResponse(inv, -10, result);
    CHECK(response.status == p::ItemStackResponsesEntryStatus::Ok && response.containers && response.containers->size() == 1);
    if (response.containers && !response.containers->empty() && !(*response.containers)[0].slots.empty()) {
        const auto& slot = (*response.containers)[0].slots[0];
        CHECK(slot.slot == 3 && slot.count == 1 && slot.itemStackId == id && slot.durabilityCorrection == 41);
    } else CHECK(false);
    mine.hotbarSlot = 0; // A just-broken tool is empty on the authoritative server.
    CHECK(Apply(inv, {mine}).ok);
    mine.hotbarSlot = 36;
    CHECK(!Apply(inv, {mine}).ok);
    // Reject a positive stack ID quoting an item no longer present in the destination.
    Entry move = Move(A::Place, C::Hotbar, 3, 1, C::Hotbar, 4);
    move.destination.stackId = id + 999;
    CHECK(!Apply(inv, {move}).ok && inv.main[4].Empty() && inv.main[3].stackId == id);
    inv.main[8] = inv.MakeStack(Id("totem_of_undying"), 1);
    CHECK(!inv.ConsumeHeldTotem());
    inv.offhand = inv.MakeStack(Id("totem_of_undying"), 1);
    inv.main[0] = inv.MakeStack(Id("totem_of_undying"), 1);
    CHECK(inv.ConsumeHeldTotem() && inv.main[0].Empty() && !inv.offhand.Empty());
    CHECK(inv.ConsumeHeldTotem() && inv.offhand.Empty());
    CHECK(!inv.ConsumeHeldTotem() && inv.main[8].count == 1);
}
static void Enchanting() {
    PlayerInventory inv;
    inv.containerKind = 12;
    inv.bookshelves = 15;
    inv.enchantSeed = 100;
    inv.levels = 50;
    inv.craft[14] = inv.MakeStack(Id("diamond_pickaxe"), 1);
    inv.craft[15] = inv.MakeStack(Id("lapis_lazuli"), 3);
    inv.enchantOffers = EnchantOffers(inv.craft[14], inv.bookshelves, inv.enchantSeed);
    CHECK(!inv.enchantOffers.empty());
    if (inv.enchantOffers.empty()) return;
    auto offer = inv.enchantOffers.back();
    const int price = offer.optionId - static_cast<int32_t>(inv.enchantSeed % 100000) * 4;
    Entry a;
    a.typeId = A::CraftRecipe;
    a.recipeNetworkId = offer.optionId;
    const std::vector<Entry> actions{a, Move(A::Consume, C::EnchantingInput, 14, 1),
        Move(A::Consume, C::EnchantingLapis, 15, price), Move(A::Take, C::CraftingOutput, 50, 1)};
    const auto original = inv.craft[14];
    inv.craft[14] = inv.MakeStack(Id("dirt"), 1);
    CHECK(!Apply(inv, actions).ok && inv.craft[15].count == 3);
    inv.craft[14] = original;
    auto r = Apply(inv, actions);
    CHECK(r.ok && r.enchanted && r.levelsSpent == price);
    CHECK(inv.main[0].networkId == Id("diamond_pickaxe") && inv.main[0].enchants == offer.enchants);
    CHECK(inv.craft[14].Empty() && inv.craft[15].count == 3 - price);
}
int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) return 1;
    const std::string data = argv[1];
    std::string error;
    auto& catalog = BlockCatalog::Instance();
    if (!catalog.Load(data + "/blocks/block_states.json", data + "/blocks/block_destroy.tsv", error, data + "/items/extra_items.txt")) {
        std::fprintf(stderr, "%s\n", error.c_str()); return 1;
    }
    if (const auto* shield = catalog.ItemByName("minecraft:shield")) net::context::SetShieldItemID(shield->networkId);
    if (argc == 3) Recipes::Instance().SetPackDir(argv[2]);
    Recipes::Instance().Load();
    ManualAndAutoCrafting();
    RepeatedIngredients();
    MineAndTotem();
    Enchanting();
    std::printf("Crafting, mining and held totems (%zu recipes): %d failures\n", Recipes::Instance().Crafting().size(), g_failed);
    return g_failed ? 1 : 0;
}
