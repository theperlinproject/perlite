#include "world/actor/projectile/Fishing.hpp"
#include "world/actor/ActorInternal.hpp"
#include "world/level/block/Waterlog.hpp"
#include "world/level/levelgen/bedrock/Biomes.hpp"
#include "world/loot/BedrockLoot.hpp"

namespace perlite::fishing {
namespace {
    bool Rod(const ItemStack& s) {
        if(s.Empty()) return false;
        const auto* item=BlockCatalog::Instance().ItemById(s.networkId);
        return item && item->name=="minecraft:fishing_rod";
    }
    const ItemStack* ActiveRod(Session& s,const Mob& h) {
        auto& inv=s.Inventory();
        // The casting hand is stored in the projectile's canPickup field (which
        // has no arrow-pickup meaning for a fishing hook).
        const auto& stack=h.canPickup?inv.offhand:inv.MainHeld();
        return Rod(stack)?&stack:nullptr;
    }
    struct Cell {int x,y,z;};
    Cell At(double x,double y,double z){return {static_cast<int>(std::floor(x)),static_cast<int>(std::floor(y)),static_cast<int>(std::floor(z))};}
    bool Loaded(ChunkManager& w,int dim,Cell p){const auto r=RangeOf(dim);return p.y>=r.minY&&p.y<=r.MaxY()&&w.Peek({p.x>>4,p.z>>4});}
    bool Water(ChunkManager& w,Cell p){return waterlog::IsWater(w.GetBlock(p.x,p.y,p.z))||waterlog::IsWater(w.GetLiquid(p.x,p.y,p.z));}
    double Distance2(const Mob& h,const Session& s){const double x=h.x-s.X(),y=h.y-s.Y(),z=h.z-s.Z();return x*x+y*y+z*z;}
    int Draw(std::mt19937& rng,int a,int b){return std::uniform_int_distribution<int>(a,b)(rng);}
    void Event(Server& s,ActorManager& a,const Mob& h,proto2259::EntityEventPacketEventId event) {
        for(auto* p:s.PlayersIn(a.Dimension()))p->MobEvent(h.id,static_cast<int>(event),0);
    }
    void Wait(Mob& h,const ItemStack& rod,std::mt19937& rng) {
        // goalTicks = waiting timer; attackCooldown = current bite window.
        // These are exclusively fishing state for this transient projectile.
        h.goalTicks=std::max(20,Draw(rng,100,600)-100*std::clamp(rod.Enchant(24),0,3));
        h.attackCooldown=0;
    }
    bool Jungle(ChunkManager& w,Cell p) {
        const auto* c=w.Column(p.x>>4,p.z>>4);if(!c)return false;
        int id=c->BlockNetBiome(p.x&15,p.y,p.z&15);
        int i=bedrock::BiomeById(id);
        return i>=0&&std::string_view(bedrock::kBiomeTable[i].name).contains("jungle");
    }
    std::vector<ItemStack> Catch(Server& server,int dim,const Mob& h,const ItemStack& rod,std::mt19937& rng) {
        bedrockloot::Context ctx;ctx.luck=std::clamp(rod.Enchant(23),0,3);ctx.difficulty=server.Config().difficulty;
        const std::string key=Jungle(server.World(dim),At(h.x,h.y,h.z))?"gameplay/jungle_fishing":"gameplay/fishing";
        if(bedrockloot::LegacyOverride(key)) {
            LootContext legacy;legacy.rng=&rng;std::vector<ItemStack> out;
            for(const auto& d:LootTables::Instance().Roll(key,legacy)){
                const auto* item=BlockCatalog::Instance().ItemByName(LootTables::BedrockItemName(d.item));
                if(!item)continue;
                for(int n=std::clamp(d.count,0,4096);n>0;){ItemStack stack;stack.networkId=item->networkId;stack.count=static_cast<uint16_t>(std::min(n,std::max(1,MaxStack(item->networkId))));out.push_back(stack);n-=stack.count;}
            }return out;
        }
        if(auto loot=bedrockloot::Roll(key,ctx,rng))return *loot;
        // Native weighted categories; luck shifts junk into treasure. No external loot pack.
        const int category=Draw(rng,1,100), luck=ctx.luck;
        const char* name=nullptr;
        bool enchanted=false;
        if(category<=5+2*luck){
            static constexpr const char* treasure[]={"minecraft:name_tag","minecraft:saddle","minecraft:nautilus_shell","minecraft:bow","minecraft:fishing_rod","minecraft:enchanted_book"};
            name=treasure[Draw(rng,0,5)];
            enchanted=std::string_view(name)=="minecraft:bow"||std::string_view(name)=="minecraft:fishing_rod"||std::string_view(name)=="minecraft:enchanted_book";
        }else if(category<=15+luck){
            static constexpr const char* junk[]={"minecraft:leather","minecraft:leather_boots","minecraft:stick","minecraft:string","minecraft:bowl","minecraft:bone","minecraft:rotten_flesh","minecraft:ink_sac","minecraft:tripwire_hook"};
            name=junk[Draw(rng,0,8)];
            if(Jungle(server.World(dim),At(h.x,h.y,h.z)) && Draw(rng,0,3)==0)name="minecraft:bamboo";
        }else{
            const int pick=Draw(rng,1,100);
            name=pick<=60?"minecraft:cod":pick<=85?"minecraft:salmon":pick<=87?"minecraft:tropical_fish":"minecraft:pufferfish";
        }
        ItemStack out;
        if(const auto* item=BlockCatalog::Instance().ItemByName(name)){
            out.networkId=item->networkId;out.count=1;
            if(enchanted){
                const std::string_view n(name);
                if(n=="minecraft:bow")out.enchants={{19,Draw(rng,1,4)},{17,Draw(rng,1,3)}};
                else if(n=="minecraft:fishing_rod")out.enchants={{23,Draw(rng,1,3)},{17,Draw(rng,1,3)}};
                else out.enchants={{17,Draw(rng,1,3)}};
                const int durability=MaxDurability(out.networkId);
                if(durability>1)out.damage=Draw(rng,durability/2,durability-1);
            }
        }
        return out.Empty()?std::vector<ItemStack>{}:std::vector<ItemStack>{out};
    }
}
    bool IsHook(const Mob& m){return m.kind==actorkind::Projectile&&m.shot==Hook;}
    bool UseRod(Server& server,Session& p){
        const auto rod=p.Inventory().Held();if(!Rod(rod))return false;
        if(!p.InGame()||p.Dead()||p.Spectator()||p.Visitor()||!std::isfinite(p.Yaw())||!std::isfinite(p.Pitch()))return true;
        const int dim=p.DimensionId();auto& actors=server.MobsIn(dim);
        static thread_local std::mt19937 rng{std::random_device{}()};
        for(const auto& h:actors.All()){
            if(!IsHook(h)||h.owner!=p.Id())continue;
            // Ignore the duplicate click-block/click-air from a single cast.
            if(h.age<3)return true;
            if(h.canPickup!=p.Inventory().offActive)return true;
            int damage=0;const auto id=h.id;
            auto& w=server.World(dim);const auto cell=At(h.x,h.y,h.z);
            if(Distance2(h,p)>32*32||!Loaded(w,dim,cell)){actors.Remove(id);return true;}
            if(h.target){
                if(auto* mob=actors.Find(h.target);mob&&mob->kind==actorkind::Mob&&!mob->deathTime){
                    mob->vx+=(p.X()-mob->x)*0.1;mob->vy+=(p.Y()-mob->y)*0.1;mob->vz+=(p.Z()-mob->z)*0.1;
                    actors.Moved(*mob);damage=5;
                }
            }else if(h.inWater&&h.attackCooldown>0&&Water(w,cell)){
                const auto loot=Catch(server,dim,h,rod,rng);
                for(const auto& stack:loot)server.SpawnItem(stack,h.x,h.y+0.15,h.z,(p.X()-h.x)*0.1,(p.Y()-h.y)*0.1+0.15,(p.Z()-h.z)*0.1,0,dim,true);
                if(!loot.empty()){server.SpawnXp(dim,p.X(),p.Y()-1.4,p.Z(),Draw(rng,1,6));damage=1;}
            }else if(h.stuck)damage=2;
            actors.Remove(id);
            if(damage)p.DamageHeld(damage);
            return true;
        }
        const double yaw=p.Yaw()*detail::kPi/180.0,pitch=p.Pitch()*detail::kPi/180.0;
        const double x=-std::sin(yaw)*std::cos(pitch),y=-std::sin(pitch),z=std::cos(yaw)*std::cos(pitch);
        auto* hook=actors.SpawnProjectile(Hook,p.X()+x*0.3,p.Y()-0.1+y*0.3,p.Z()+z*0.3,x*1.25,y*1.25,z*1.25,p.Id(),p.Inventory().offActive);
        if(hook){hook->persistent=false;for(auto* s:server.PlayersIn(dim))s->PlaySoundTo("random.bow",p.X(),p.Y(),p.Z(),0.5f,1.0f);}
        return true;
    }
    bool Tick(Server& server,ActorManager& actors,Mob& h,std::mt19937& rng){
        auto* owner=server.FindSession(h.owner);const int dim=actors.Dimension();
        if(!owner||!owner->InGame()||owner->Dead()||owner->Spectator()||owner->Visitor()||owner->DimensionId()!=dim||Distance2(h,*owner)>32*32)return true;
        const auto* rod=ActiveRod(*owner,h);if(!rod)return true;
        auto& w=server.World(dim);auto cell=At(h.x,h.y,h.z);if(!Loaded(w,dim,cell))return true;
        if(h.target){
            auto* mob=actors.Find(h.target);
            if(!mob||mob->deathTime||mob->kind!=actorkind::Mob)return true;
            h.x=mob->x;h.y=mob->y+MobRegistry::Instance().BodyOf(*mob).height*0.6;h.z=mob->z;
            if(Distance2(h,*owner)>32*32||!Loaded(w,dim,At(h.x,h.y,h.z)))return true;
            h.vx=h.vy=h.vz=0;return false;
        }
        if(h.stuck){if(BlockSolid(w.GetBlock(cell.x,cell.y,cell.z)))return false;h.stuck=false;}
        if(h.inWater){
            if(!Water(w,cell)){h.inWater=false;h.attackCooldown=h.goalTicks=0;}
            else{
                // Stay in the top water cell, with a short downward bob on a bite.
                for(int i=0;i<8;++i){Cell next{cell.x,cell.y+1,cell.z};if(!Loaded(w,dim,next)||!Water(w,next))break;++cell.y;}
                h.y=cell.y+(h.attackCooldown>0?0.48:0.86);h.vx=h.vy=h.vz=0;
                if(h.attackCooldown>0){if(--h.attackCooldown==0)Wait(h,*rod,rng);}
                else if(h.goalTicks<=0)Wait(h,*rod,rng);
                else {
                    const int speed=server.Raining()?2:1;
                    h.goalTicks=std::max(0,h.goalTicks-speed);
                    if(h.goalTicks==0){h.attackCooldown=Draw(rng,20,40);Event(server,actors,h,proto2259::EntityEventPacketEventId::FishHookHook);for(auto* s:server.PlayersIn(dim))s->PlaySoundTo("random.splash",h.x,h.y,h.z,0.7f,1.0f);}
                    else if(h.goalTicks<=20&&h.goalTicks%5==0)Event(server,actors,h,proto2259::EntityEventPacketEventId::FishHookTease);
                }
                return false;
            }
        }
        // Sweep each small flight step; never generate chunks for a hook.
        const double dx=h.vx,dy=h.vy,dz=h.vz;
        const int steps=std::clamp(static_cast<int>(std::ceil(std::sqrt(dx*dx+dy*dy+dz*dz)*8)),1,64);
        const double x0=h.x,y0=h.y,z0=h.z;
        for(int i=1;i<=steps;++i){const double t=static_cast<double>(i)/steps;const double x=x0+dx*t,y=y0+dy*t,z=z0+dz*t;cell=At(x,y,z);
            if(!Loaded(w,dim,cell))return true;
            if(BlockSolid(w.GetBlock(cell.x,cell.y,cell.z))){h.x=x;h.y=y;h.z=z;h.stuck=true;h.vx=h.vy=h.vz=0;return false;}
            if(Water(w,cell)){h.x=x;h.y=cell.y+0.86;h.z=z;h.inWater=true;h.vx=h.vy=h.vz=0;Wait(h,*rod,rng);Event(server,actors,h,proto2259::EntityEventPacketEventId::FishHookBubble);return false;}
            for(const auto& m:actors.All()){
                if(m.kind!=actorkind::Mob||m.projectile||m.deathTime||m.health<=0||m.id==h.owner)continue;
                const auto body=MobRegistry::Instance().BodyOf(m);const double r=body.width*0.5+0.125;
                if(std::abs(x-m.x)<=r&&std::abs(z-m.z)<=r&&y>=m.y-0.125&&y<=m.y+body.height+0.125){h.target=m.id;h.x=x;h.y=y;h.z=z;h.vx=h.vy=h.vz=0;return false;}
            }
        }
        h.x=x0+dx;h.y=y0+dy;h.z=z0+dz;h.vx*=0.92;h.vz*=0.92;h.vy=(h.vy-0.03)*0.92;
        return h.age>1200;
    }
}
