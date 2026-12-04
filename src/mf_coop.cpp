#include "mf_coop.h"
#include "mf_quit.h"
#include "mf_skin.h"
#include "mf_skin_pack.h"
#include "mf_hooks.h"
#include "mf_widescreen.h"
#include "gba_ppu.h"
#include "../gbarecomp/src/gba/sha1.h"
#include "multiplayer_launch.h"
#include "multiplayer_session.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using gba::GbaBus;
using gbarecomp::GbaMultiplayerSession;
using Byte = std::uint8_t;
using Word = std::uint16_t;

// AMTE USA RAM layout, with separate progress handling for the MARS patch.
constexpr unsigned area_offset = 0x002c;
constexpr unsigned room_offset = 0x002d;
constexpr unsigned minimap_x_offset = 0x0031;
constexpr unsigned minimap_y_offset = 0x0032;
constexpr unsigned spriteset_offset = 0x0052;
constexpr unsigned disable_soft_reset_offset = 0x0025;
constexpr unsigned sprites_offset = 0x0140;
constexpr unsigned sprite_size = 56;
constexpr unsigned sprite_count = 24;
constexpr unsigned projectiles_offset = 0x0960;
constexpr unsigned projectile_size = 32;
constexpr unsigned projectile_count = 16;
constexpr unsigned map_reason_offset = 0x0b84;
constexpr unsigned pause_phase_offset = 0x0b85;
constexpr unsigned event_offset = 0x0b87;
constexpr unsigned mode_offset = 0x0bde;
constexpr unsigned submode_offset = 0x0be0;
constexpr unsigned camera_offset = 0x1228;
constexpr unsigned samus_offset = 0x1244;
constexpr unsigned equipment_offset = 0x1310;
constexpr unsigned hide_samus_offset = 0x134a;
constexpr unsigned pause_data_offset = 0x1484;
constexpr unsigned collected_tanks_offset = 0x37200;
constexpr unsigned tank_counts_offset = 0x003b;
constexpr unsigned collecting_tank_offset = 0x0026;
constexpr unsigned area_count = 7;

Word read16(const Byte* bytes) {
    return Word(bytes[0] | unsigned(bytes[1]) << 8);
}

std::uint32_t read32(const Byte* bytes) {
    return read16(bytes) | std::uint32_t(read16(bytes + 2)) << 16;
}

constexpr unsigned mars_minor_count=103, mars_minor_stride=16;
constexpr unsigned mars_major_count=24, mars_major_stride=4;
constexpr unsigned mars_minor_ptr=0x7ff004, mars_major_ptr=0x7ff008;
constexpr unsigned mars_increments_ptr=0x7ff00c;
constexpr unsigned mars_permanent_upgrades=0x003b;
constexpr unsigned mars_major_locations=0x06b4, mars_story_flags=0x06b8;
constexpr unsigned mars_reload_weapon_gfx=0x5731;

const Byte* mars_table(std::span<const Byte> rom, unsigned pointer, std::size_t length) {
    constexpr std::uint32_t base=0x08000000;
    if (rom.size()<pointer+4) return nullptr;
    const auto addr=read32(rom.data()+pointer);
    if (addr<base || addr-base>rom.size() || length>rom.size()-(addr-base)) return nullptr;
    return rom.data()+(addr-base);
}

int verify_mars_rom(const Byte* bytes, std::size_t size) {
    // Match fixed code from the MARS 0.18.1 USA patch. The patcher can change
    // the start, items, graphics, and layout tables without touching this code.
    if (size<8*1024*1024 || std::string_view(reinterpret_cast<const char*>(bytes+0xac),4)!="AMTE" ||
        gba::sha1(bytes+0x803e4,16).hex()!="2ecc39f01dff5c9d024aa8f692f55674af7668cf" ||
        gba::sha1(bytes+0x6c498,16).hex()!="2ac0b99fbb59652f3ec82e86fb2a9f3d0d2aa17b") return 0;
    const auto rom=std::span(bytes,size);
    const auto* minors=mars_table(rom,mars_minor_ptr,mars_minor_count*mars_minor_stride);
    const auto* majors=mars_table(rom,mars_major_ptr,mars_major_count*mars_major_stride);
    if (!minors || !majors || !mars_table(rom,mars_increments_ptr,10)) return 0;
    for (unsigned i=0; i<mars_minor_count; ++i) {
        const auto* item=minors+i*mars_minor_stride;
        if (item[0]>=area_count || (item[5]>28 && item[5]!=0xff)) return 0;
    }
    for (unsigned i=0; i<mars_major_count; ++i) {
        const Byte item=majors[i*mars_major_stride];
        if (item>28 && item!=0xff) return 0;
    }
    return 1;
}

// Non-zero = supported for co-op. The value names the ROM in the launcher
// (see LauncherModel::compatibility_netplay_kind): 1 randomizer (MARS),
// 2 Fusion Debug, 3 other USA-layout image (e.g. padded retail dump).
int verify_alternate_rom(const Byte* bytes, std::size_t size) {
    if (verify_mars_rom(bytes,size)) return 1;
    if (!mf_has_usa_coop_layout(bytes,size)) return 0;
    return mf_is_usa_debug_rom(bytes,size) ? 2 : 3;
}

void write16(Byte* bytes, Word value) {
    bytes[0] = static_cast<Byte>(value);
    bytes[1] = static_cast<Byte>(value >> 8);
}

struct Room {
    Word mode;
    Word phase;
    Byte area;
    Byte number;
    Byte spriteset;

    explicit Room(const GbaBus& bus) : mode(read16(bus.iwram_ptr()+mode_offset)),
        phase(read16(bus.iwram_ptr()+submode_offset)), area(bus.iwram_ptr()[area_offset]),
        number(bus.iwram_ptr()[room_offset]), spriteset(bus.iwram_ptr()[spriteset_offset]) {}

    bool playing() const { return mode==1 && phase==2 && area<area_count; }
    bool same_location(const Room& other) const {
        return area==other.area && number==other.number;
    }
    bool shares_enemies(const Room& other) const {
        return playing() && other.playing() && same_location(other) && spriteset==other.spriteset;
    }
};

struct Enemy {
    static constexpr Word exists = 1;
    static constexpr Byte destroyed = 0x10;
    static constexpr Byte secondary = 0x80;
    Byte id;
    Byte room_slot;
    Byte parent_slot;
    Byte properties;
    Word health;
    Word status;
    Byte flash;
    Byte frozen;

    Enemy() = default;
    explicit Enemy(const Byte* sprite) : id(sprite[0x1d]), room_slot(sprite[0x1e]),
        parent_slot(sprite[0x23]), properties(sprite[0x34]), health(read16(sprite+0x14)),
        status(read16(sprite)), flash(sprite[0x2c]), frozen(sprite[0x32]) {}

    bool active() const { return status&exists; }
    bool combatant() const { return active() && (health || (properties&destroyed)); }
    bool same_actor(const Enemy& other) const {
        return id==other.id && room_slot==other.room_slot && parent_slot==other.parent_slot &&
            ((properties ^ other.properties)&secondary)==0;
    }
};

using EnemyList = std::array<Enemy, sprite_count>;

EnemyList sample_enemies(const GbaBus& bus) {
    EnemyList result;
    for (unsigned i=0; i<sprite_count; ++i)
        result[i] = Enemy(bus.iwram_ptr()+sprites_offset+i*sprite_size);
    return result;
}

void update_sprite_visibility(Byte* sprite, const Byte* ram) {
    const int x=(int(read16(sprite+4))-read16(ram+camera_offset))/4;
    const int y=(int(read16(sprite+2))-read16(ram+camera_offset+2))/4;
    const bool visible=(read16(sprite)&Enemy::exists) &&
        x+sprite[0x29]>=0 && x-sprite[0x29]<240 && y+sprite[0x28]>=0 && y-sprite[0x27]<160;
    write16(sprite,Word((read16(sprite)&~2u)|(visible ? 2 : 0)));
}

void finish_combined_hit(Byte* sprite, Byte* ram) {
    // A simultaneous hit can exhaust HP even if neither individual shot was
    // lethal. Supply the native death flags so the enemy AI can finish it.
    sprite[0x34]|=Enemy::destroyed;
    sprite[0x32]=0;
    sprite[0x20]=0;
    const bool turns_into_x=sprite[0x2a]>=0x20 && sprite[0x2a]<0x50;
    if (turns_into_x) sprite[0x24]=0x57;
    sprite[0x26]=turns_into_x ? 1 : 40;
    if (sprite[0x33] && ram[samus_offset+32]==1) ram[samus_offset+32]=2;
}

void share_enemies(GbaBus& a, GbaBus& b, const EnemyList& before_a, const EnemyList& before_b,
                   bool a_was_here, bool b_was_here) {
    auto* left=a.iwram_ptr();
    auto* right=b.iwram_ptr();
    for (unsigned i=0; i<sprite_count; ++i) {
        auto* sa=left+sprites_offset+i*sprite_size;
        auto* sb=right+sprites_offset+i*sprite_size;
        const Enemy ea(sa), eb(sb);
        const auto& old_a=before_a[i];
        const auto& old_b=before_b[i];
        const bool same_before=a_was_here && b_was_here && old_a.combatant() &&
            old_b.combatant() && old_a.same_actor(old_b);
        const bool removed_a=same_before && !ea.active() && eb.same_actor(old_b);
        const bool removed_b=same_before && !eb.active() && ea.same_actor(old_a);
        if (removed_a || removed_b) {
            // Native death animations and despawn may clear the whole slot.
            if (ea.active()!=eb.active())
                write16(ea.active() ? sa : sb, 0);
            continue;
        }
        if (!ea.combatant() || !eb.combatant() || !ea.same_actor(eb)) continue;
        if (same_before && (!ea.same_actor(old_a) || !eb.same_actor(old_b))) continue;
        const bool a_hit=same_before && (ea.health<old_a.health ||
            ea.frozen>old_a.frozen || ((ea.flash&0x7f)>(old_a.flash&0x7f)));
        const bool b_hit=same_before && (eb.health<old_b.health ||
            eb.frozen>old_b.frozen || ((eb.flash&0x7f)>(old_b.flash&0x7f)));
        // A cartridge which registered the hit supplies the entire resulting
        // native actor state, including the kill pose, freeze and hit flash.
        const bool use_b=a_was_here!=b_was_here ? b_was_here :
            ea.health!=eb.health ? eb.health<ea.health : b_hit && !a_hit;
        auto* source=use_b ? sb : sa;
        auto* destination=use_b ? sa : sb;
        const Byte local_collision_timer=destination[0x26];
        const Byte local_standing=destination[0x33];
        constexpr Word contact_bits=0x1800;
        const Word local_contact=read16(destination)&contact_bits;
        std::copy_n(source,sprite_size,destination);
        if (!(destination[0x34]&Enemy::destroyed)) {
            destination[0x26]=local_collision_timer;
            destination[0x33]=local_standing;
            write16(destination,Word((read16(destination)&~contact_bits)|local_contact));
        }
        if (a_hit && b_hit && old_a.health==old_b.health && ea.health<old_a.health &&
            eb.health<old_b.health && ea.health && eb.health) {
            const int remaining=int(ea.health)+eb.health-old_a.health;
            const auto shared=Word(std::max(0,remaining));
            write16(sa+0x14,shared);
            write16(sb+0x14,shared);
            if (!shared) {
                finish_combined_hit(sa,left);
                finish_combined_hit(sb,right);
            }
        }
        update_sprite_visibility(destination,use_b ? left : right);
    }
}

void share_ability(Byte* a, Byte* b, unsigned offset) {
    a[offset] = b[offset] = Byte(a[offset] | b[offset]);
}

void increase16(Byte* current, unsigned learned, unsigned maximum, bool refill) {
    const unsigned capacity=read16(current+2);
    if (capacity+learned>maximum) return;
    write16(current+2,Word(capacity+learned));
    write16(current,Word(refill ? capacity+learned : std::min(capacity+learned,read16(current)+learned)));
}

void increase_bombs(Byte* equipment, unsigned learned) {
    if (equipment[9]+learned>254) return;
    equipment[9]=Byte(equipment[9]+learned);
    equipment[8]=Byte(std::min<unsigned>(equipment[9],equipment[8]+learned));
}

void apply_tank(GbaBus& bus, Byte kind) {
    auto* equipment=bus.iwram_ptr()+equipment_offset;
    switch (kind) {
    case 1: increase16(equipment+4,5,255,false); break;
    case 2: increase16(equipment,100,2099,true); break;
    case 3: increase_bombs(equipment,2); break;
    }
}

void copy_room_tile(GbaBus& destination, const GbaBus& source, unsigned x, unsigned y) {
    auto* ram=destination.iwram_ptr();
    const auto* remote=source.iwram_ptr();
    constexpr unsigned layers[]={0x8c,0x9c}; // BG1, clipdata
    constexpr unsigned maps[]={0x2c000,0x26000};
    constexpr unsigned map_capacity=0x3000/2;
    for (unsigned i=0; i<2; ++i) {
        const auto width=read16(ram+layers[i]+4);
        const auto height=read16(ram+layers[i]+6);
        const unsigned index=y*width+x;
        if (x>=width || y>=height || index>=map_capacity ||
            read16(remote+layers[i]+4)!=width || read16(remote+layers[i]+6)!=height ||
            read32(ram+layers[i])!=0x02000000u+maps[i] ||
            read32(remote+layers[i])!=0x02000000u+maps[i]) return;
    }
    for (unsigned i=0; i<2; ++i) {
        const unsigned index=y*read16(ram+layers[i]+4)+x;
        const auto value=read16(source.ewram_ptr()+maps[i]+index*2);
        write16(destination.ewram_ptr()+maps[i]+index*2,value);
    }
    const int screen_x=int(x)-read16(ram+camera_offset)/64;
    const int screen_y=int(y)-read16(ram+camera_offset+2)/64;
    if (screen_x < -4 || screen_x > 18 || screen_y < -4 || screen_y > 13) return;
    // Refresh the visible BG1 tile from the local tileset.
    const auto tilemap=read32(ram+0x4ddc);
    const auto index=y*read16(ram+layers[0]+4)+x;
    const auto tile=read16(destination.ewram_ptr()+maps[0]+index*2);
    if (tilemap<0x08000000 || tilemap-0x08000000+tile*8u+8>destination.rom_size()) return;
    const auto* metatile=destination.rom_ptr()+tilemap-0x08000000+tile*8u;
    auto* target=destination.vram_ptr()+0x1000+(x&16)*0x80+(y&15)*128+(x&15)*4;
    std::copy_n(metatile,4,target);
    std::copy_n(metatile+4,4,target+64);
}

template <unsigned stride, unsigned section_size, unsigned list_offset, unsigned count_offset,
          typename Apply>
void merge_room_records(GbaBus& a, GbaBus& b, const Apply& apply) {
    for (unsigned area=0; area<area_count; ++area) {
        constexpr unsigned per_section=section_size/stride;
        const unsigned limit=area==0 ? per_section*2 : per_section;
        const unsigned offset=list_offset+(area==0 ? 0 : (area+1)*section_size);
        auto* left=a.ewram_ptr()+offset;
        auto* right=b.ewram_ptr()+offset;
        if (std::equal(left,left+limit*stride,right)) continue;
        const auto merge=[&](Byte* to, const Byte* from, GbaBus& dest, const GbaBus& source) {
            unsigned size=0;
            while (size<limit && to[size*stride]!=0xff) ++size;
            for (unsigned i=0; i<limit && size<limit; ++i) {
                const auto* record=from+i*stride;
                if (record[0]==0xff) break;
                if constexpr (stride==4) {
                    if (record[1]<1 || record[1]>3) continue;
                }
                unsigned j=0;
                while (j<size && !std::equal(record,record+stride,to+j*stride)) ++j;
                if (j!=size) continue;
                std::copy_n(record,stride,to+size*stride);
                ++size;
                apply(dest,source,area,record);
            }
            dest.iwram_ptr()[count_offset+area]=Byte(size);
            // Simultaneous pickups can be appended in opposite order. Use
            // the same deterministic ordering once both records are shared.
            std::array<std::array<Byte,stride>,per_section*2> records;
            for (unsigned i=0; i<size; ++i) std::copy_n(to+i*stride,stride,records[i].data());
            std::sort(records.begin(),records.begin()+size);
            for (unsigned i=0; i<size; ++i) std::copy_n(records[i].data(),stride,to+i*stride);
        };
        merge(left,right,a,b);
        merge(right,left,b,a);
    }
}

bool four_tile_block(const GbaBus& bus, unsigned x, unsigned y) {
    const auto* ram=bus.iwram_ptr();
    const auto width=read16(ram+0xa0);
    const auto index=y*width+x;
    if (x>=width || y>=read16(ram+0xa2) || index>=0x3000/2 ||
        read32(ram+0x9c)!=0x02026000) return false;
    const auto block=read16(bus.ewram_ptr()+0x26000+2*index);
    const auto behaviors=read32(ram+0x4de4);
    if (block&0x8000 || behaviors<0x08000000 ||
        behaviors-0x08000000+2*block+2>bus.rom_size()) return false;
    return read16(bus.rom_ptr()+behaviors-0x08000000+2*block)==17;
}

void refresh_room_trigger(GbaBus& bus, const Room& room) {
    auto* ram=bus.iwram_ptr();
    constexpr unsigned trigger=0x0b8a;
    constexpr unsigned event_table=0x575a60, events=110, record_size=12;
    ram[trigger]=0;
    if (bus.rom_size()<event_table+events*record_size) return;
    for (unsigned event=ram[event_offset]+1; event<events; ++event) {
        const auto* record=bus.rom_ptr()+event_table+event*record_size;
        const unsigned flags=record[8];
        if (!record[7] && !(flags&1) && record[0]==room.area && record[1]==room.number+1) {
            // Position triggers are safe in an already-loaded room. The
            // native room loader handles entry-only events and their effects.
            if (record[2]!=0xff) ram[trigger]=Byte(event);
            break;
        }
        if (!(flags&2)) break;
    }
}

void apply_mars_item(GbaBus& bus, Byte kind, const Byte* increments) {
    auto* ram=bus.iwram_ptr();
    auto* equipment=ram+equipment_offset;
    const auto step=[&](unsigned index) { return std::bit_cast<std::int16_t>(read16(increments+index*2)); };
    const auto increase=[&](unsigned offset,int amount,int maximum) {
        write16(equipment+offset,Word(std::clamp(read16(equipment+offset)+amount,0,maximum)));
    };
    switch (kind) {
    case 2: // missile data
    case 24: {
        const int amount=step(kind==2 ? 3 : 0);
        increase(4,amount,999);
        increase(6,amount,999);
        break;
    }
    case 25:
        increase(2,step(1),9999);
        write16(equipment,read16(equipment+2));
        break;
    case 15: // power bomb data
    case 26: {
        const int amount=step(kind==15 ? 4 : 2);
        equipment[8]=Byte(std::clamp(equipment[8]+amount,0,99));
        equipment[9]=Byte(std::clamp(equipment[9]+amount,0,99));
        break;
    }
    case 28: ++ram[mars_permanent_upgrades+3]; break; // infant Metroid count
    }
}

void share_mars_progress(GbaBus& a, GbaBus& b, const Room& room_a, const Room& room_b) {
    auto* left=a.iwram_ptr();
    auto* right=b.iwram_ptr();
    // MARS backs up permanent ability flags for equipment reloads.
    for (unsigned i=0; i<3; ++i) share_ability(left,right,mars_permanent_upgrades+i);
    for (unsigned offset=0x06ae; offset<mars_major_locations; ++offset) share_ability(left,right,offset);
    share_ability(left,right,mars_story_flags);
    share_ability(left,right,mars_story_flags+1);

    // Security upgrades are independent bits. A seed can start with no
    // unlocks. The reactor-outage event, rather than the mask, identifies
    // whether this console is temporarily disabling its locks.
    constexpr unsigned security=equipment_offset+13;
    const auto during_outage=[](const Byte* ram) {
        return ram[event_offset]>=0x47 && ram[event_offset]<0x4e;
    };
    const Byte unlocked=Byte((left[during_outage(left) ? 0x001d : security] |
                              right[during_outage(right) ? 0x001d : security])&0x1f);
    for (auto* ram : {left,right}) {
        if (during_outage(ram)) ram[0x001d]=unlocked;
        else ram[security]=ram[0x001c]=unlocked;
    }

    if (left[collecting_tank_offset] || right[collecting_tank_offset]) return;
    auto* tanks_a=a.ewram_ptr()+collected_tanks_offset;
    auto* tanks_b=b.ewram_ptr()+collected_tanks_offset;
    const bool minors_changed=!std::equal(tanks_a,tanks_a+(mars_minor_count+7)/8,tanks_b);
    const bool majors_changed=!std::equal(left+mars_major_locations,left+mars_major_locations+3,
                                          right+mars_major_locations);
    if (!minors_changed && !majors_changed) return;
    const auto rom=std::span(a.rom_ptr(),a.rom_size());
    const auto* minors=mars_table(rom,mars_minor_ptr,mars_minor_count*mars_minor_stride);
    const auto* majors=mars_table(rom,mars_major_ptr,mars_major_count*mars_major_stride);
    const auto* increments=mars_table(rom,mars_increments_ptr,10);
    const auto share_items=[&](Byte* l,Byte* r,unsigned count,const Byte* table,
                               unsigned stride,unsigned kind_offset,bool minor) {
        for (unsigned byte=0; byte<(count+7)/8; ++byte) {
            unsigned changed=l[byte]^r[byte];
            const Byte combined=Byte(l[byte]|r[byte]);
            while (changed) {
                const unsigned bit=std::countr_zero(changed);
                const unsigned index=byte*8+bit;
                changed&=changed-1;
                if (index>=count) continue;
                const bool from_left=l[byte]&(1u<<bit);
                auto& source=from_left ? a : b;
                auto& destination=from_left ? b : a;
                const auto* item=table+index*stride;
                apply_mars_item(destination,item[kind_offset],increments);
                if (minor && room_a.same_location(room_b) &&
                    room_a.area==item[0] && room_a.number==item[1])
                    copy_room_tile(destination,source,item[3],item[4]);
            }
            l[byte]=r[byte]=combined;
        }
    };
    if (minors_changed)
        share_items(tanks_a,tanks_b,mars_minor_count,minors,mars_minor_stride,5,true);
    if (majors_changed)
        share_items(left+mars_major_locations,right+mars_major_locations,
                    mars_major_count,majors,mars_major_stride,0,false);
}

template <bool mars>
void share_progress(GbaBus& a, GbaBus& b, const Room& room_a, const Room& room_b) {
    auto* left=a.iwram_ptr();
    auto* right=b.iwram_ptr();
    auto* eq_a=left+equipment_offset;
    auto* eq_b=right+equipment_offset;
    for (unsigned offset : {10u,11u,14u}) {
        if constexpr (mars) {
            if (offset!=14) {
                if (eq_a[offset]!=(eq_a[offset]|eq_b[offset])) left[mars_reload_weapon_gfx]=1;
                if (eq_b[offset]!=(eq_a[offset]|eq_b[offset])) right[mars_reload_weapon_gfx]=1;
            }
        }
        share_ability(eq_a,eq_b,offset);
    }
    // Bit 7 describes a local scene transformation, not a suit unlock.
    const Byte suit_upgrades=Byte((eq_a[12]|eq_b[12])&0x7f);
    if constexpr (mars) {
        if ((eq_a[12]&0x7f)!=suit_upgrades) left[mars_reload_weapon_gfx]=1;
        if ((eq_b[12]&0x7f)!=suit_upgrades) right[mars_reload_weapon_gfx]=1;
    }
    eq_a[12]=Byte((eq_a[12]&0x80)|suit_upgrades);
    eq_b[12]=Byte((eq_b[12]&0x80)|suit_upgrades);
    const auto same_room=[&](unsigned area,Byte room) {
        return room_a.same_location(room_b) && room_a.area==area && room_a.number==room;
    };
    if constexpr (mars) share_mars_progress(a,b,room_a,room_b);
    else if (!left[collecting_tank_offset] && !right[collecting_tank_offset])
        merge_room_records<4,256,collected_tanks_offset,tank_counts_offset>(a,b,
            [&](GbaBus& dest,const GbaBus& source,unsigned area,const Byte* record) {
                apply_tank(dest,record[1]);
                if (same_room(area,record[0])) copy_room_tile(dest,source,record[2],record[3]);
            });
    merge_room_records<3,512,0x36000,0x0033>(a,b,
        [&](GbaBus& dest,const GbaBus& source,unsigned area,const Byte* record) {
            if (!same_room(area,record[0])) return;
            const unsigned width=four_tile_block(dest,record[1],record[2]) ? 2 : 1;
            for (unsigned y=0; y<width; ++y)
                for (unsigned x=0; x<width; ++x)
                    copy_room_tile(dest,source,record[1]+x,record[2]+y);
        });
    constexpr unsigned visited_map=0x37c00;
    for (unsigned i=0; i<area_count*128; ++i)
        share_ability(a.ewram_ptr()+visited_map,b.ewram_ptr()+visited_map,i);
    if constexpr (mars) return;
    // Story events encode the order of the common campaign. Gate security
    // state follows the later event, including the temporary power outage.
    if (left[event_offset]!=right[event_offset]) {
        auto* source=left[event_offset]>right[event_offset] ? left : right;
        auto* dest=source==left ? right : left;
        for (unsigned offset : {event_offset,0x001cu,0x001du,0x0b88u,equipment_offset+13})
            dest[offset]=source[offset];
        refresh_room_trigger(source==left ? b : a,source==left ? room_b : room_a);
    }
    if (eq_a[13]==eq_b[13] && (left[0x1c]==eq_a[13] || right[0x1c]==eq_b[13]))
        left[0x1c]=right[0x1c]=eq_a[13];
    for (unsigned offset=0x06ae; offset<0x06b8; offset+=2) {
        const auto combined=Word(read16(left+offset)|read16(right+offset));
        write16(left+offset,combined);
        write16(right+offset,combined);
    }
    share_ability(left,right,0x06b9); // lowered water
}

unsigned native_save_in_progress(GbaMultiplayerSession& session);

void share_cartridge_save(GbaBus& source, GbaBus& destination) {
    const auto bytes=source.save().sram_bytes();
    if (!destination.save().load_sram_bytes(bytes.data(),bytes.size()))
        throw std::runtime_error("could not share the completed cartridge save");

    // Continue on the Game Over screen reads the cached slot in RAM.
    // The primary and backup copies live together in the EWRAM SRAM mirror.
    constexpr unsigned current_slot=0x0b8d, slot_headers=0x0b94;
    constexpr unsigned slot_count=3, header_size=20;
    constexpr unsigned slot_data=0x38200, slot_pair_size=0x2400;
    const auto slot=source.iwram_ptr()[current_slot];
    if (slot>=slot_count) return;
    const auto header=slot_headers+slot*header_size;
    const auto data=slot_data+slot*slot_pair_size;
    destination.iwram_ptr()[current_slot]=slot;
    std::copy_n(source.iwram_ptr()+header,header_size,destination.iwram_ptr()+header);
    std::copy_n(source.ewram_ptr()+data,slot_pair_size,destination.ewram_ptr()+data);
}

unsigned coop_game_input_mask(GbaMultiplayerSession& session) {
    const unsigned seats=session.input_count();
    const auto& host=session.input_machine(0).bus;
    const auto mode=Room(host).mode;
    const bool briefing=mode==3 && host.iwram_ptr()[map_reason_offset]==1;
    const unsigned all_seats=(1u<<seats)-1u;
    if (mode!=0 && mode!=7 && !briefing) return all_seats;
    for (unsigned seat=1;seat<seats;++seat) {
        const auto& peer=session.input_machine(seat).bus;
        if (Room(peer).mode!=mode || (briefing && peer.iwram_ptr()[map_reason_offset]!=1))
            return all_seats;
    }
    return 1u;
}

template <bool mars>
void coop_frame(GbaMultiplayerSession& session, const Word* buttons, std::size_t count) {
    if (count<2 || count>4 || count!=session.input_count())
        throw std::invalid_argument("Fusion co-op requires two to four controller inputs");
    const auto seats=static_cast<unsigned>(count);
    const auto bus=[&](unsigned seat) -> GbaBus& { return session.input_machine(seat).bus; };
    const auto saving=native_save_in_progress(session);

    std::vector<Room> before;
    std::vector<EnemyList> enemies_before;
    before.reserve(seats);
    enemies_before.reserve(seats);
    for (unsigned seat=0; seat<seats; ++seat) {
        before.emplace_back(bus(seat));
        enemies_before.push_back(sample_enemies(bus(seat)));
    }

    std::vector<Word> inputs(buttons,buttons+count);
    // Menus, file select and the pause map are shared screens. Mirrors the
    // two-player behavior for every additional seat.
    if (coop_game_input_mask(session)==1)
        for (unsigned seat=1; seat<seats; ++seat) inputs[seat]=inputs[0];

    session.run_frame(inputs);
    std::vector<Room> after;
    after.reserve(seats);
    for (unsigned seat=0; seat<seats; ++seat) after.emplace_back(bus(seat));
    if (const char* trace=std::getenv("GBARECOMP_COOP_TRACE"); trace && *trace) {
        static unsigned last_mode=~0u;
        if (after[0].mode!=last_mode) {
            last_mode=after[0].mode;
            std::fprintf(stderr,"coop: seat0 mode=%u phase=%u area=%u room=%u seats=%u\n",
                         after[0].mode,after[0].phase,after[0].area,after[0].number,seats);
        }
        static bool last_playing=false;
        const bool playing=after[0].playing();
        if (playing && !last_playing)
            std::fprintf(stderr,"coop: gameplay seats=%u area=%u room=%u save_mask=%u\n",
                         seats,after[0].area,after[0].number,saving);
        last_playing=playing;
    }

    // Enemies belong to the room, not the pair. The lowest seat in a room is
    // its merge hub; each other player in that room folds into the hub in
    // seat order, so an actor damaged by any player keeps the most advanced
    // native state. The hub's live pre-merge snapshot is used for each fold,
    // preserving the existing hit/despawn rules.
    for (unsigned hub=0; hub<seats; ++hub) {
        if (!after[hub].playing()) continue;
        bool is_hub=true;
        for (unsigned earlier=0; earlier<hub; ++earlier)
            if (after[earlier].shares_enemies(after[hub])) { is_hub=false; break; }
        if (!is_hub) continue;
        bool merged=false;
        for (unsigned other=hub+1; other<seats; ++other) {
            if (!after[hub].shares_enemies(after[other])) continue;
            // The first fold compares the hub's pre-frame snapshot; later
            // folds compare its already-advanced state so damage accumulates.
            const auto hub_before=merged ? sample_enemies(bus(hub)) : enemies_before[hub];
            share_enemies(bus(hub),bus(other),hub_before,enemies_before[other],
                before[hub].shares_enemies(after[hub]),before[other].shares_enemies(after[other]));
            merged=true;
        }
    }

    // Permanent progress is global. The lowest playing seat is the hub; two
    // passes let a pickup found on any player reach every other player the
    // same frame without O(N^2) full-RAM comparisons.
    unsigned hub=seats;
    for (unsigned seat=0; seat<seats; ++seat)
        if (after[seat].playing()) { hub=seat; break; }
    if (hub<seats) {
        for (unsigned other=0; other<seats; ++other)
            if (other!=hub && after[other].playing())
                share_progress<mars>(bus(hub),bus(other),after[hub],after[other]);
        for (unsigned other=0; other<seats; ++other)
            if (other!=hub && after[other].playing())
                share_progress<mars>(bus(hub),bus(other),after[hub],after[other]);
    }

    if (saving && !native_save_in_progress(session)) {
        const unsigned source_seat=std::countr_zero(saving & 0xfu);
        if (source_seat<seats) {
            auto& source=bus(source_seat);
            for (unsigned seat=0; seat<seats; ++seat)
                if (seat!=source_seat) share_cartridge_save(source,bus(seat));
        }
    }
}

unsigned native_save_in_progress(GbaMultiplayerSession& session) {
    unsigned saving=0;
    for (unsigned seat=0; seat<session.input_count(); ++seat) {
        const auto& bus=session.input_machine(seat).bus;
        const auto* ram=bus.iwram_ptr();
        if (!Room(bus).playing() || !ram[disable_soft_reset_offset]) continue;
        // The save confirmation cursor stays alive for QuickSave stages
        // 0–3 and removes itself after the backup copy has finished.
        constexpr Byte save_cursor=38;
        for (unsigned i=0; i<sprite_count; ++i) {
            const auto* sprite=ram+sprites_offset+i*sprite_size;
            const Enemy cursor(sprite);
            if (cursor.active() && cursor.id==save_cursor &&
                (cursor.properties&Enemy::secondary) &&
                (sprite[0x24]==0x38 || sprite[0x24]==0x3a || sprite[0x24]==0x3c)) {
                saving|=1u<<seat;
                break;
            }
        }
    }
    return saving;
}

const Byte* rom_region(const GbaBus& bus, std::uint32_t address, std::size_t size) {
    if (address<0x08000000) return nullptr;
    const auto offset=address-0x08000000;
    if (offset>bus.rom_size() || size>bus.rom_size()-offset) return nullptr;
    return bus.rom_ptr()+offset;
}

constexpr unsigned screen_width=240, screen_height=160;
constexpr int object_width[3][4]={{8,16,32,64},{16,32,32,64},{8,8,16,32}};
constexpr int object_height[3][4]={{8,16,32,64},{8,8,16,32},{16,32,32,64}};
constexpr unsigned samus_palette_offset = 0x4d28;
constexpr unsigned samus_palette_length_offset = 0x4d88;
constexpr unsigned samus_vram_bytes = MfSamusTiles{}.size();

int signed_offset(unsigned encoded, unsigned range) {
    const int value=int(encoded&(range-1));
    return value<int(range/2) ? value : value-int(range);
}

// Match GbaPpu's 5 -> 8 bit expansion and apply a clean, luminance-preserving
// HSV hue rotation for remote players 2..4. Black outlines (low value) and
// neutral highlights (low saturation) stay untouched so sprites never get
// muddy halos or washed-out edges.
std::array<Byte, 3> decode_player_color(Word rgb, int hue_shift_deg) {
    const unsigned r5 = rgb & 31u;
    const unsigned g5 = (rgb >> 5) & 31u;
    const unsigned b5 = (rgb >> 10) & 31u;
    const Byte r = Byte((r5 << 3) | (r5 >> 2));
    const Byte g = Byte((g5 << 3) | (g5 >> 2));
    const Byte b = Byte((b5 << 3) | (b5 >> 2));
    if (hue_shift_deg == 0) return {r, g, b};
    const int max_c = std::max({int(r), int(g), int(b)});
    const int min_c = std::min({int(r), int(g), int(b)});
    const int delta = max_c - min_c;
    // Keep black outlines, deep shadows, and neutral whites/greys exact.
    if (max_c <= 24 || delta <= 16) return {r, g, b};
    float h = 0.0f;
    if (max_c == r)      h = 60.0f * float(int(g) - int(b)) / float(delta);
    else if (max_c == g) h = 60.0f * (2.0f + float(int(b) - int(r)) / float(delta));
    else                 h = 60.0f * (4.0f + float(int(r) - int(g)) / float(delta));
    h += float(hue_shift_deg);
    while (h < 0.0f) h += 360.0f;
    while (h >= 360.0f) h -= 360.0f;
    const float c = float(delta);
    const float sector = h / 60.0f;
    const float x = c * (1.0f - std::abs(std::fmod(sector, 2.0f) - 1.0f));
    const float m = float(min_c);
    float rr = 0.0f, gg = 0.0f, bb = 0.0f;
    if (sector < 1.0f)      { rr = c; gg = x; bb = 0; }
    else if (sector < 2.0f) { rr = x; gg = c; bb = 0; }
    else if (sector < 3.0f) { rr = 0; gg = c; bb = x; }
    else if (sector < 4.0f) { rr = 0; gg = x; bb = c; }
    else if (sector < 5.0f) { rr = x; gg = 0; bb = c; }
    else                    { rr = c; gg = 0; bb = x; }
    return {
        Byte(std::clamp(int(rr + m + 0.5f), 0, 255)),
        Byte(std::clamp(int(gg + m + 0.5f), 0, 255)),
        Byte(std::clamp(int(bb + m + 0.5f), 0, 255)),
    };
}

// Hue rotation per player seat: P1 keeps authentic Samus colors; P2/P3/P4 get
// distinct, high-contrast suit palettes with black outlines preserved.
constexpr int player_hue_shifts[4] = {0, 140, 245, 65};

void draw_object(std::span<Byte> output, const GbaBus& remote, Word attr0, Word attr1, Word attr2,
                 int anchor_x, int anchor_y, bool flip_x, bool flip_y, unsigned palette,
                 int hue_shift_deg, const Byte* samus_sheet, const Byte* samus_pal,
                 unsigned samus_pal_colors, int clip_left, int clip_right) {
    if (output.size() % (screen_height * 3u) != 0) return;
    const int view_width = int(output.size() / (screen_height * 3u));
    if (view_width < int(screen_width) || view_width > 576) return;
    const int view_offset = (view_width - int(screen_width)) / 2;
    const unsigned shape=attr0>>14;
    if (shape==3 || (attr0&0x300)) return; // regular GBA OBJ graphics
    const int width=object_width[shape][attr1>>14];
    const int height=object_height[shape][attr1>>14];
    const int dx=signed_offset(attr1,512);
    const int dy=signed_offset(attr0,256);
    const int x=anchor_x+(flip_x ? -dx-width : dx);
    const int y=anchor_y+(flip_y ? -dy-height : dy);
    flip_x=flip_x!=bool(attr1&0x1000);
    flip_y=flip_y!=bool(attr1&0x2000);
    if (x>=clip_right || x+width<=clip_left || y>=int(screen_height) || y+height<=0) return;
    const bool depth8=attr0&0x2000;
    const unsigned tile_stride=(remote.io().raw()[0]&0x40) ? (width/8)*(depth8 ? 2 : 1) : 32;
    const unsigned first_tile=(attr2&0x3ff)&(depth8 ? ~1u : ~0u);
    const unsigned palette_start=depth8 ? 0 : (((attr2>>12)+palette)&15)*16;
    const auto* vram=remote.vram_ptr()+0x10000;
    const auto* colors=remote.pal_ptr()+0x200;
    std::array<std::array<Byte, 3>, 16> pal4{};
    if (!depth8) {
        for (unsigned c = 1; c < 16; ++c) {
            const unsigned idx = palette_start + c;
            const Word rgb = (samus_pal && idx < samus_pal_colors)
                ? read16(samus_pal + idx * 2)
                : read16(colors + idx * 2);
            pal4[c] = decode_player_color(rgb, hue_shift_deg);
        }
    }
    for (int out_y=std::max(0,y); out_y<std::min(int(screen_height),y+height); ++out_y) {
        const unsigned sy=flip_y ? height-1-(out_y-y) : out_y-y;
        for (int out_x=std::max(clip_left,x); out_x<std::min(clip_right,x+width); ++out_x) {
            const unsigned sx=flip_x ? width-1-(out_x-x) : out_x-x;
            const unsigned tile=first_tile+(sy/8)*tile_stride+(sx/8)*(depth8 ? 2 : 1);
            const unsigned row=(sy&7)*(depth8 ? 8 : 4);
            const unsigned offset=(tile*32+row+(depth8 ? sx&7 : (sx&7)/2))&0x7fff;
            unsigned color=(samus_sheet && offset<samus_vram_bytes) ? samus_sheet[offset] : vram[offset];
            if (!depth8) color=(color>>((sx&1)*4))&15;
            if (!color) continue;
            auto* dst=output.data()+(out_y*view_width+out_x+view_offset)*3;
            if (!depth8) {
                dst[0]=pal4[color][0];
                dst[1]=pal4[color][1];
                dst[2]=pal4[color][2];
            } else {
                const unsigned idx=palette_start+color;
                const Word rgb=(samus_pal && idx<samus_pal_colors)
                    ? read16(samus_pal+idx*2)
                    : read16(colors+idx*2);
                const auto c=decode_player_color(rgb,hue_shift_deg);
                dst[0]=c[0]; dst[1]=c[1]; dst[2]=c[2];
            }
        }
    }
}

void draw_oam(std::span<Byte> output, const GbaBus& remote, std::uint32_t address, int x, int y,
              bool flip_x=false, bool flip_y=false, unsigned palette=0, int hue_shift_deg=0,
              const Byte* samus_sheet=nullptr, const Byte* samus_pal=nullptr,
              unsigned samus_pal_colors=0, int clip_left=0, int clip_right=240) {
    const auto* header=rom_region(remote,address,2);
    if (!header || header[0]>32) return;
    const auto* data=rom_region(remote,address+2,header[0]*6);
    if (!data) return;
    // In GBA OAM, the lower index is in front when priorities coincide.
    for (unsigned i=header[0]; i>0; --i) {
        const auto* part=data+(i-1)*6;
        draw_object(output,remote,read16(part),read16(part+2),read16(part+4),x,y,
            flip_x,flip_y,palette,hue_shift_deg,samus_sheet,samus_pal,samus_pal_colors,
            clip_left,clip_right);
    }
}

using Color = std::array<Byte,3>;
constexpr Color map_label_background{12,19,38};
constexpr Color map_player_colors[]={{255,206,104},{118,234,255},
                                     {140,255,140},{255,140,255}};
constexpr std::string_view map_player_ids[]={"1","2","3","4"};
constexpr std::string_view map_area_names[]={"MAIN DECK", "SECTOR 1", "SECTOR 2", "SECTOR 3",
    "SECTOR 4", "SECTOR 5", "SECTOR 6"};

struct OutputView {
    int width = int(screen_width);
    int offset = 0;
};

OutputView output_view(std::span<Byte> output) {
    if (output.size() % (screen_height * 3u) != 0) return {0, 0};
    const int width = int(output.size() / (screen_height * 3u));
    if (width < int(screen_width) || width > 576) return {0, 0};
    return {width, (width - int(screen_width)) / 2};
}

void map_pixel(std::span<Byte> output, int x, int y, const Color& color,
               const OutputView& view) {
    if (x < -view.offset || y < 0 ||
        x >= view.width - view.offset || y >= int(screen_height)) return;
    std::copy(color.begin(),color.end(),
              output.data()+(y*view.width+x+view.offset)*3);
}

void map_label(std::span<Byte> output, int x, int y, const Color& color,
               std::string_view text, const OutputView& view) {
    struct Glyph { char character; std::array<Byte,5> rows; };
    static constexpr Glyph glyphs[]={
        {'1',{2,6,2,2,7}}, {'2',{7,1,7,4,7}}, {'3',{7,1,7,1,7}}, {'4',{5,5,7,1,1}},
        {'5',{7,4,7,1,7}}, {'6',{7,4,7,5,7}}, {'A',{2,5,7,5,5}}, {'C',{7,4,4,4,7}},
        {'D',{6,5,5,5,6}}, {'E',{7,4,6,4,7}}, {'I',{7,2,2,2,7}}, {'K',{5,5,6,5,5}},
        {'M',{5,7,7,5,5}}, {'N',{5,7,7,7,5}}, {'O',{7,5,5,5,7}}, {'P',{6,5,6,4,4}},
        {'R',{6,5,6,5,5}}, {'S',{7,4,7,1,7}}, {'T',{7,2,2,2,2}},
    };
    const int width=int(text.size())*4+1;
    for (int row=-1; row<6; ++row)
        for (int col=-1; col<width-1; ++col)
            map_pixel(output,x+col,y+row,map_label_background,view);
    for (const char character:text) {
        const auto* glyph=std::ranges::find(glyphs,character,&Glyph::character);
        if (glyph!=std::end(glyphs))
            for (unsigned row=0; row<5; ++row)
                for (unsigned col=0; col<3; ++col)
                    if (glyph->rows[row]&(4u>>col)) map_pixel(output,x+col,y+row,color,view);
        x+=4;
    }
}

void draw_coop_map(std::span<Byte> output, const GbaBus& local, const GbaBus& remote,
                   const Room& local_room, const Room& remote_room, unsigned remote_seat,
                   const OutputView& view, const gbarecomp::GbaNetplayPresentationState& state) {
    const auto* l=local.iwram_ptr();
    const auto* r=remote.iwram_ptr();
    const int x=r[minimap_x_offset], y=r[minimap_y_offset];
    if ((!remote_room.playing() && remote_room.mode!=3) || remote_room.area>=area_count ||
        x>=32 || y>=32 || remote_seat>=std::size(map_player_colors)) return;
    const auto& color=map_player_colors[remote_seat];
    const std::string_view player_id=map_player_ids[remote_seat];
    if (local_room.playing() && local_room.area==remote_room.area) {
        const int dx=x-l[minimap_x_offset], dy=y-l[minimap_y_offset];
        // The three HUD map tiles start at native X=214. A completed wide
        // frame may have docked that group beside the right edge; restored or
        // incomplete mirrors retain the native label position.
        int map_x = 214;
        if (state.complete && state.width > int(screen_width) && !state.pillarbox)
            mf_widescreen_minimap_x(&local, &map_x);
        if (std::abs(dx)<=1 && std::abs(dy)<=1)
            map_label(output,map_x+11+dx*8,12+dy*8,color,player_id,view);
        return;
    }
    const auto* pause=l+pause_data_offset;
    if (local_room.mode!=3 || l[pause_phase_offset]!=2 || l[map_reason_offset]!=2 ||
        pause[0]!=0 || pause[0x28]!=0) return; // normal map tab, past its fade-in
    if (pause[0x212]!=remote_room.area) {
        // Each pause map shows a single area. Name the teammate's area while
        // they are on a different deck instead of pinning them to a wrong tile.
        std::array<char,12> label{'P',player_id[0],' '};
        const auto area=map_area_names[remote_room.area];
        std::copy(area.begin(),area.end(),label.begin()+3);
        map_label(output,8,16,color,{label.data(),3+area.size()},view);
        return;
    }
    const auto* io=local.io().raw();
    // Normalize the hardware scroll before subtracting it. Wrapping the
    // difference would put a tile just beyond the right edge on the left.
    const int map_x=x*8+4-signed_offset(read16(io+0x1c),512);
    const int map_y=y*8+4-signed_offset(read16(io+0x1e),512);
    const int clamped_x=std::clamp(map_x,7,232), clamped_y=std::clamp(map_y,18,139);
    map_label(output,clamped_x-1,clamped_y-2,color,player_id,view);
    const int dx=map_x<clamped_x ? -1 : map_x>clamped_x ? 1 : 0;
    const int dy=map_y<clamped_y ? -1 : map_y>clamped_y ? 1 : 0;
    if (dx || dy) {
        const int arrow_x=clamped_x+dx*5, arrow_y=clamped_y+dy*5;
        map_pixel(output,arrow_x,arrow_y,color,view);
        map_pixel(output,arrow_x-dx-dy,arrow_y-dy+dx,color,view);
        map_pixel(output,arrow_x-dx+dy,arrow_y-dy-dx,color,view);
    }
}

void enqueue_hires_oam(unsigned view_width, int view_offset, const GbaBus& remote,
                       std::uint32_t address, int anchor_x, int anchor_y,
                       std::uint32_t atlas_id, unsigned scale,
                       const Byte* samus_pal, unsigned samus_pal_colors,
                       int clip_left, int clip_right) {
    const auto* header = rom_region(remote, address, 2);
    if (!header || header[0] > 32) return;
    const auto* data = rom_region(remote, address + 2, header[0] * 6);
    if (!data) return;
    const auto* colors = remote.pal_ptr() + 0x200;
    const bool obj_1d = (remote.io().raw()[0] & 0x40) != 0;
    for (unsigned i = header[0]; i > 0; --i) {
        const auto* part = data + (i - 1) * 6;
        const Word attr0 = read16(part);
        const Word attr1 = read16(part + 2);
        const Word attr2 = read16(part + 4);
        const unsigned shape = attr0 >> 14;
        if (shape == 3 || (attr0 & 0x300) || (attr0 & 0x2000)) continue;
        const int width = object_width[shape][attr1 >> 14];
        const int height = object_height[shape][attr1 >> 14];
        const int dx = signed_offset(attr1, 512);
        const int dy = signed_offset(attr0, 256);
        gba::HiresObjExternalDraw draw{};
        draw.sx = anchor_x + dx + view_offset;
        draw.sy = anchor_y + dy;
        draw.sw = width;
        draw.sh = height;
        draw.clip_left = clip_left + view_offset;
        draw.clip_right = clip_right + view_offset;
        draw.tile_num = attr2 & 0x3FFu;
        draw.vertical_stride = obj_1d ? static_cast<std::uint32_t>(width / 8) : 32u;
        draw.hflip = (attr1 & 0x1000) != 0;
        draw.vflip = (attr1 & 0x2000) != 0;
        draw.atlas_id = atlas_id;
        draw.tile_count = 128u;
        draw.scale = scale;
        // Remote teammates default to priority 2 (behind foreground BG0/HUD, in front of BG2/3).
        const unsigned prio = (attr2 >> 10) & 3u;
        draw.key = static_cast<std::uint16_t>((prio > 0 ? prio : 2u) * 256u + 127u);
        draw.respect_occlusion = true;
        const unsigned palette_start = ((attr2 >> 12) & 15u) * 16u;
        for (unsigned c = 0; c < 16; ++c) {
            const unsigned idx = palette_start + c;
            const Word rgb = (samus_pal && idx < samus_pal_colors)
                ? read16(samus_pal + idx * 2)
                : read16(colors + idx * 2);
            draw.palette_rgb555[c * 2] = Byte(rgb & 0xff);
            draw.palette_rgb555[c * 2 + 1] = Byte((rgb >> 8) & 0xff);
        }
        gba::append_hires_obj_external(view_width, screen_height, draw);
    }
}

void compose_coop(GbaMultiplayerSession& session, unsigned seat, Byte* pixels, std::size_t size,
                  const gbarecomp::GbaNetplayPresentationState& state) {
    const std::span output(pixels,size);
    const OutputView view=output_view(output);
    if (view.width<int(screen_width) || seat>=session.input_count()) return;
    gba::clear_hires_obj_external(static_cast<unsigned>(view.width), screen_height);
    const bool margins_active = state.complete && !state.pillarbox;
    const int clip_left = margins_active && !state.pillarbox_left
                              ? -view.offset : 0;
    const int clip_right = margins_active && !state.pillarbox_right
                               ? view.width-view.offset : int(screen_width);
    const auto& local=session.input_machine(seat).bus;
    const Room local_room(local);
    for (unsigned remote_seat=0; remote_seat<session.input_count(); ++remote_seat) {
        if (remote_seat==seat) continue;
        const auto& remote=session.input_machine(remote_seat).bus;
        const Room remote_room(remote);
        draw_coop_map(output,local,remote,local_room,remote_room,remote_seat,view,state);
        if (!local_room.playing() || !remote_room.playing() ||
            !local_room.same_location(remote_room)) continue;
        const auto* r=remote.iwram_ptr();
        if (r[hide_samus_offset]) continue;
        const int camera_x=read16(local.iwram_ptr()+camera_offset)/4;
        const int camera_y=read16(local.iwram_ptr()+camera_offset+2)/4;
        for (unsigned i=0; i<projectile_count; ++i) {
            const auto* p=r+projectiles_offset+i*projectile_size;
            if (!(p[0]&1) || (p[0]&4)) continue;
            const int x=read16(p+10)/4-camera_x;
            const int y=read16(p+8)/4-camera_y;
            if (x < clip_left-64 || x >= clip_right+64 ||
                y < -64 || y >= int(screen_height)+64) continue;
            const auto frame=rom_region(remote,read32(p+4)+std::uint32_t(read16(p+12))*8,4);
            if (frame) draw_oam(output,remote,read32(frame),x,y,p[0]&0x40,p[0]&0x20,p[17],
                                0,nullptr,nullptr,0,clip_left,clip_right);
        }
        const auto* samus=r+samus_offset;
        const auto* graphics=r+mf_samus_graphics_offset;
        int x=read16(samus+22)/4-camera_x;
        int y=read16(samus+24)/4-camera_y+2;
        const Word slope=read16(samus+30);
        if (samus[1]>=12 && samus[1]<=15) {
            if (slope) y+=2;
        } else if (slope&0x30) {
            x+=(slope&0x10) ? 2 : -2;
            y+=1;
        }
        const auto arm=read32(graphics+0x28);
        const auto placement=read16(graphics+0x26);
        MfSamusTiles samus_sheet;
        const auto& skin = mf_peer_skin(remote_seat);
        mf_samus_tiles(remote, samus_sheet, skin);
        const unsigned pal_bytes = std::min<unsigned>(read16(r + samus_palette_length_offset), 96u);
        const unsigned pal_colors = pal_bytes / 2u;
        const Byte* samus_pal = pal_colors ? (r + samus_palette_offset) : nullptr;
        std::array<Byte,96> custom_palette{};
        if (samus_pal && !skin.empty()) {
            mf_samus_palettes(remote, skin, samus_pal, custom_palette.data(), pal_colors / 16u);
            samus_pal = custom_palette.data();
        }
        const int hue_shift = skin.empty() ? player_hue_shifts[remote_seat] : 0;
        if (skin.scale() > 1) {
            thread_local std::vector<Byte> peer_hires;
            mf_samus_hires_tiles(remote, peer_hires, skin);
            const std::uint32_t atlas_id = gba::add_hires_obj_external_atlas(
                static_cast<unsigned>(view.width), screen_height,
                peer_hires.data(), 128u, skin.scale());
            if (placement & 0x1000)
                enqueue_hires_oam(static_cast<unsigned>(view.width), view.offset, remote, arm, x, y,
                                  atlas_id, skin.scale(), samus_pal, pal_colors,
                                  clip_left, clip_right);
            const std::uint32_t body_oam_addr = read32(graphics);
            MfSkinPack::ResolvedFrame rf{};
            if (body_oam_addr >= 0x08000000u && skin.find_frame(body_oam_addr - 0x08000000u, rf)) {
                const std::uint32_t fs_atlas = gba::add_hires_obj_external_sprite(
                    static_cast<unsigned>(view.width), screen_height,
                    rf.pixels_4bpp, rf.width, rf.height, skin.scale());
                gba::HiresObjExternalDraw draw{};
                draw.sx = x + view.offset;
                draw.sy = y;
                draw.clip_left = clip_left + view.offset;
                draw.clip_right = clip_right + view.offset;
                draw.hflip = rf.hflip;
                draw.vflip = rf.vflip;
                draw.atlas_id = fs_atlas;
                draw.scale = skin.scale();
                draw.key = static_cast<std::uint16_t>(2u * 256u + 127u);
                draw.respect_occlusion = true;
                draw.is_full_sprite = true;
                draw.fs_offset_x = rf.offset_x;
                draw.fs_offset_y = rf.offset_y;
                draw.fs_width = rf.width;
                draw.fs_height = rf.height;
                const auto* colors = remote.pal_ptr() + 0x200;
                for (unsigned c = 0; c < 16u; ++c) {
                    const Word rgb = (samus_pal && c < pal_colors)
                        ? read16(samus_pal + c * 2u)
                        : read16(colors + c * 2u);
                    draw.palette_rgb555[c * 2u] = Byte(rgb & 0xff);
                    draw.palette_rgb555[c * 2u + 1u] = Byte((rgb >> 8) & 0xff);
                }
                gba::append_hires_obj_external(static_cast<unsigned>(view.width), screen_height, draw);
            } else {
                enqueue_hires_oam(static_cast<unsigned>(view.width), view.offset, remote, body_oam_addr, x, y,
                                  atlas_id, skin.scale(), samus_pal, pal_colors,
                                  clip_left, clip_right);
            }
            if (placement & 0x2000)
                enqueue_hires_oam(static_cast<unsigned>(view.width), view.offset, remote, arm, x, y,
                                  atlas_id, skin.scale(), samus_pal, pal_colors,
                                  clip_left, clip_right);
        } else {
            if (placement&0x1000)
                draw_oam(output,remote,arm,x,y,false,false,0,hue_shift,samus_sheet.data(),samus_pal,pal_colors,
                         clip_left,clip_right);
            draw_oam(output,remote,read32(graphics),x,y,false,false,0,hue_shift,samus_sheet.data(),samus_pal,pal_colors,
                     clip_left,clip_right);
            if (placement&0x2000)
                draw_oam(output,remote,arm,x,y,false,false,0,hue_shift,samus_sheet.data(),samus_pal,pal_colors,
                         clip_left,clip_right);
        }
    }
}
} // namespace

bool mf_is_mars_rom(const std::uint8_t* rom, std::size_t size) {
    return verify_mars_rom(rom, size);
}

void mf_configure_coop(gbarecomp::GbaNetplayLaunch& launch) {
    launch.setup_instance=[](gbarecomp::GbaInstance& instance) {
        mf_widescreen_register_bus(&instance.bus);
        instance.execution.interpret_missing_rom=true;
        instance.execution.force_interp=[](std::uint32_t, int) { return 1; };
        instance.execution.interpret_all=true;
    };
    launch.view_policy.supported=true;
    launch.view_policy.max_view_width=284;
    launch.view_policy.max_adaptive_view_width=304;
    launch.view_policy.adaptive_supported=true;
    launch.view_policy.share_native_text_background=true;
    launch.view_policy.init=mf_widescreen_init;
    launch.view_policy.frame=mf_widescreen_frame;
    launch.view_policy.reset=[] { mf_widescreen_init(0,0); };
    launch.game_rules.rom_init=[](const std::uint8_t* rom, std::size_t size) {
        mf_widescreen_set_rom(rom, size);
        mf_skin_begin_rom(rom, size);
    };
    launch.game_rules.shared_cartridge=true;
    launch.game_rules.immediate_rollback=true;
    launch.game_rules.run_frame=coop_frame<false>;
    launch.game_rules.game_input_mask=coop_game_input_mask;
    launch.game_rules.compose=compose_coop;
    launch.game_rules.save_in_progress=native_save_in_progress;
    launch.game_rules.patch_rom=[](std::uint8_t* rom, std::size_t size) {
        mf_apply_quit_patch(rom,size,true);
    };
    launch.game_rules.quit_stage=[](GbaMultiplayerSession& session, unsigned seat) {
        return mf_quit_prompt_stage(session.input_machine(seat).bus.iwram_ptr());
    };
    launch.verify_alternate_rom=verify_alternate_rom;
    launch.configure_alternate_rom=[](gbarecomp::GbaNetplayLaunch& alternate,
                                       const gbarecomp::GbaNetplayBoot& boot) {
        const auto& rom=*boot.rom;
        if (verify_mars_rom(rom.data(),rom.size()))
            alternate.game_rules.run_frame=coop_frame<true>;
    };
}
