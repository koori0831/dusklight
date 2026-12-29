#include "showcase.hpp"

#ifdef VITA_SHOWCASE

#include "JSystem/J2DGraph/J2DPicture.h"
#include "JSystem/J2DGraph/J2DScreen.h"
#include "JSystem/J2DGraph/J2DTextBox.h"
#include "JSystem/J2DGraph/J2DWindow.h"
#include "JSystem/J3DGraphAnimator/J3DAnimation.h"
#include "JSystem/J3DGraphAnimator/J3DMaterialAnm.h"
#include "JSystem/J3DGraphBase/J3DDrawBuffer.h"
#include "JSystem/J3DGraphBase/J3DMaterial.h"
#include "JSystem/JKernel/JKRExpHeap.h"
#include "JSystem/JKernel/JKRMemArchive.h"
#include "JSystem/JKernel/JKRSolidHeap.h"
#include "JSystem/JParticle/JPAEmitter.h"
#include "JSystem/JParticle/JPAEmitterManager.h"
#include "JSystem/JParticle/JPAResource.h"
#include "JSystem/JParticle/JPAResourceManager.h"
#include "d/d_com_inf_game.h"
#include "d/d_drawlist.h"
#include "d/d_kankyo.h"
#include "d/d_particle.h"
#include "d/d_resorce.h"
#include "dusk/logging.h"
#include "log.hpp"
#include "m_Do/m_Do_dvd_thread.h"
#include "m_Do/m_Do_ext.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <memory>
#include <vector>

namespace {

/** The drawing thread may be this many pictures behind, and still read the things of a picture. */
constexpr int StepsBeforeFree = 4;

std::deque<std::string> read_lines(const char* name) {
    std::deque<std::string> lines;
    if (FILE* file = std::fopen((std::string(vita::DataFolder) + "/" + name).c_str(), "r")) {
        char line[128];
        while (std::fgets(line, sizeof line, file)) {
            std::string text = line;
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
                text.pop_back();
            }
            if (!text.empty()) {
                lines.push_back(text);
            }
        }
        std::fclose(file);
    }
    return lines;
}

cXyz player_position() {
    const fopAc_ac_c* player = dComIfGp_getPlayer(0);
    return player ? cXyz(player->current.pos.x, player->current.pos.y + 100.0f, player->current.pos.z) : cXyz(0.0f, 0.0f, 0.0f);
}

/** What is shown one after another. */
class Show {
public:
    virtual ~Show() = default;
    /** False at the end. */
    virtual bool step() = 0;
};

// ---------------------------------------------------------------- models

/** What pieces of a broken pot are: a model that a particle draws, see dPa_modelEcallBack::model_c. */
class PieceOfModel : public J3DPacket {
public:
    J3DModelData* model = nullptr;
    dKy_tevstr_c* light = nullptr;
    Mtx place;

    void draw() override {
        j3dSys.reinitGX();
        dKy_setLight_again();
        dKy_GxFog_set();
        model->syncJ3DSys();
        J3DShape::resetVcdVatCache();
        for (J3DMaterial* material = model->getJointNodePointer(0)->getMesh(); material != nullptr; material = material->getNext()) {
            const u16 texture = material->getTevBlock() ? material->getTevBlock()->getTexNo(0) : 0xFFFF;
            if (texture == 0xFFFF || !material->getSharedDisplayListObj()) {
                continue;
            }
            material->loadSharedDL();
            material->getShape()->loadPreDrawSetting();
            if (material->getMaterialAnm() != nullptr) {
                material->getMaterialAnm()->calc(material);
            }
            material->calc(place);
            model->getTexture()->loadGX(texture, GX_TEXMAP0);
            dKy_setLight_again();
            dKy_Global_amb_set(light);
            dKy_GxFog_tevstr_set(light);
            Mtx view;
            MTXConcat(j3dSys.getViewMtx(), place, view);
            GXLoadPosMtxImm(view, 0);
            GXLoadNrmMtxImm(view, 0);
            material->getShape()->simpleDrawCache();
        }
        GXSetNumIndStages(0);
        J3DShape::resetVcdVatCache();
        j3dSys.reinitGX();
    }
};

class Models : public Show {
    enum class State { Next, Loading, Showing, Leaving } state = State::Next;

    struct Item {
        J3DModelData* data;
        J3DModel* model;
        bool warps;
        PieceOfModel piece;
        dKy_tevstr_c light;
        std::vector<J3DAnmTevRegKey*> registers;
        std::vector<J3DAnmTextureSRTKey*> places;
        std::vector<J3DAnmTexPattern*> patterns;
        std::vector<J3DAnmColor*> colors;
    };

    std::deque<std::string> names = read_lines("models.txt");
    size_t total = names.size(), shown = 0, count = 0;
    std::string name;
    std::unique_ptr<dRes_info_c> archive;  // not that of the scene
    std::vector<std::unique_ptr<Item>> items;
    JKRSolidHeap* heap = nullptr;
    int at = 0, steps = 0;

    static bool is_model(u32 type) {
        return type == 'BMDR' || type == 'BMDV' || type == 'BMDE' || type == 'BMWR' || type == 'BMWE' || type == 'BMDP' ||
               type == 'BMDG' || type == 'BMDA';
    }

    void collect(dRes_info_c* info) {
        if (!info || !info->getArchive()) {
            return;
        }
        JKRArchive* archive = info->getArchive();
        const size_t first = items.size();
        std::vector<std::pair<u32, void*>> animations;
        for (int i = 0; i < archive->countDirectory(); i++) {
            const JKRArchive::SDIDirEntry& node = archive->mNodes[i];
            const u32 type = node.type;
            for (u32 file = node.first_file_index, j = 0; j < node.num_entries; j++, file++) {
                if (!archive->isFileEntry(file)) {
                    continue;
                }
                void* resource = info->getRes(file);
                if (!resource) {
                    continue;
                }
                if (type == 'ARC ') {
                    std::string inner = archive->mStringTable + (archive->findIdxResource(file)->type_flags_and_name_offset & 0xFFFFFF);
                    collect(dComIfG_getObjectResInfo(inner.substr(0, inner.size() - 4).c_str()));
                } else if (is_model(type)) {
                    auto item = std::make_unique<Item>();
                    item->data = static_cast<J3DModelData*>(resource);
                    item->warps = type == 'BMWR' || type == 'BMWE';
                    items.push_back(std::move(item));
                } else if (type == 'BRK ' || type == 'BTK ' || type == 'BTP ' || type == 'BPK ') {
                    animations.push_back({type, resource});
                }
            }
        }
        for (size_t i = first; i < items.size(); i++) {
            Item& item = *items[i];
            J3DModelData* data = item.data;
            const auto fits = [](u16 number, const auto& id) {
                for (u16 k = 0; k < number; k++) {
                    if (id(k) != 0xFFFF) {
                        return true;
                    }
                }
                return false;
            };
            for (auto& [type, resource] : animations) {
                if (type == 'BRK ') {
                    auto* anm = static_cast<J3DAnmTevRegKey*>(resource);
                    anm->searchUpdateMaterialID(data);
                    if (fits(anm->getCRegUpdateMaterialNum(), [&](u16 k) { return anm->getCRegUpdateMaterialID(k); }) ||
                        fits(anm->getKRegUpdateMaterialNum(), [&](u16 k) { return anm->getKRegUpdateMaterialID(k); })) {
                        item.registers.push_back(anm);
                    }
                } else if (type == 'BTK ') {
                    auto* anm = static_cast<J3DAnmTextureSRTKey*>(resource);
                    anm->searchUpdateMaterialID(data);
                    if (fits(anm->getUpdateMaterialNum(), [&](u16 k) { return anm->getUpdateMaterialID(k); })) {
                        item.places.push_back(anm);
                    }
                } else if (type == 'BTP ') {
                    auto* anm = static_cast<J3DAnmTexPattern*>(resource);
                    anm->searchUpdateMaterialID(data);
                    if (fits(anm->getUpdateMaterialNum(), [&](u16 k) { return anm->getUpdateMaterialID(k); })) {
                        item.patterns.push_back(anm);
                    }
                } else {
                    auto* anm = static_cast<J3DAnmColor*>(resource);
                    anm->searchUpdateMaterialID(&data->getMaterialTable());
                    if (fits(anm->getUpdateMaterialNum(), [&](u16 k) { return anm->getUpdateMaterialID(k); })) {
                        item.colors.push_back(anm);
                    }
                }
            }
        }
    }

    void create() {
        collect(archive.get());
        steps = 0;
        if (items.empty()) {
            return;
        }
        heap = mDoExt_createSolidHeapFromGameToCurrent(0, 0x20);
        for (auto& item : items) {
            item->model = heap ? mDoExt_J3DModel__create(item->data, 0x80000, 0x11000084) : nullptr;
            dKy_tevstr_init(&item->light, dComIfGp_roomControl_getStayNo(), 0xFF);
            if (!item->model) {
                DuskLog.warn("Showcase: no memory for a model of {}", name);
                continue;
            }
            for (u16 i = 0; i < item->data->getMaterialNum(); i++) {
                if (item->data->getMaterialNodePointer(i)->getTevBlock() == nullptr || item->data->getMaterialName() == nullptr) {
                    DuskLog.warn("Showcase: a material of {} has no stages", name);
                    item->model = nullptr;
                    break;
                }
            }
            for (u16 i = 0; i < item->data->getShapeNum(); i++) {
                item->data->getShapeNodePointer(i)->show();
            }
            for (size_t n : {item->registers.size(), item->places.size(), item->patterns.size(), item->colors.size()}) {
                steps = std::max(steps, int(n) * 3);
            }
        }
        if (heap) {
            mDoExt_restoreCurrentHeap();
            mDoExt_adjustSolidHeap(heap);
        }
        steps = std::clamp(steps, 4, 30);
        count += items.size();
    }

    /** One of the animations, at its start, middle or end. */
    template <class T>
    T* pose(std::vector<T*>& all) {
        if (all.empty()) {
            return nullptr;
        }
        T* anm = all[size_t(at / 3) % all.size()];
        anm->setFrame(float(std::max(0, anm->getFrameMax() - 1)) * float(at % 3) / 2.0f);
        return anm;
    }

    void show() {
        cXyz position = player_position();
        for (auto& pointer : items) {
            Item& item = *pointer;
            if (!item.model) {
                continue;
            }
            J3DModelData* data = item.data;
            J3DAnmTevRegKey* registers = pose(item.registers);
            J3DAnmTextureSRTKey* places = pose(item.places);
            J3DAnmTexPattern* pattern = pose(item.patterns);
            J3DAnmColor* colors = pose(item.colors);
            if (registers) {
                registers->searchUpdateMaterialID(data);
                data->entryTevRegAnimator(registers);
            }
            if (places) {
                places->searchUpdateMaterialID(data);
                data->entryTexMtxAnimator(places);
            }
            if (pattern) {
                pattern->searchUpdateMaterialID(data);
                data->entryTexNoAnimator(pattern);
            }
            if (colors) {
                colors->searchUpdateMaterialID(&data->getMaterialTable());
                data->getMaterialTable().entryMatColorAnimator(colors);
            }
            if (item.warps) {
                at % 4 < 2 ? dRes_info_c::offWarpMaterial(data) : dRes_info_c::onWarpMaterial(data);
            }

            const bool ground = at % 2 != 0;
            g_env_light.settingTevStruct(ground ? 0x10 : 0, &position, &item.light);
            g_env_light.setLightTevColorType_MAJI(item.model, &item.light);
            MTXTrans(item.model->getBaseTRMtx(), position.x, position.y, position.z);
            if (ground) {
                dKy_bg_MAxx_proc(item.model);
            }
            ground ? dComIfGd_setListBG() : dComIfGd_setList();
            // An object of the scene may have the same model, with a function that wants to know the object.
            std::vector<J3DJointCallBack> functions;
            for (u16 i = 0; i < data->getJointNum(); i++) {
                functions.push_back(data->getJointNodePointer(i)->getCallBack());
                data->getJointNodePointer(i)->setCallBack(nullptr);
            }
            mDoExt_modelUpdateDL(item.model);
            for (u16 i = 0; i < data->getJointNum(); i++) {
                data->getJointNodePointer(i)->setCallBack(functions[i]);
            }
            dComIfGd_setList();
            if (data->getJointNum() == 1) {
                item.piece.model = data;
                item.piece.light = &item.light;
                MTXCopy(item.model->getBaseTRMtx(), item.piece.place);
                dComIfGd_getOpaListBG()->entryImm(&item.piece, 0);
            }
            if (registers) {
                data->removeTevRegAnimator(registers);
            }
            if (places) {
                data->removeTexMtxAnimator(places);
            }
            if (pattern) {
                data->removeTexNoAnimator(pattern);
            }
            if (colors) {
                data->removeMatColorAnimator(colors);
            }
        }
    }

public:
    bool step() override {
        switch (state) {
        case State::Next:
            if (names.empty()) {
                DuskLog.info("Showcase: {} models of {} archives", count, total);
                return false;
            }
            name = names.front();
            names.pop_front();
            DuskLog.info("Showcase: show {} of {}: {}", ++shown, total, name);
            archive = std::make_unique<dRes_info_c>();
            if (const size_t slash = name.rfind('/'); archive->set(name.substr(slash + 1).c_str(), name.substr(0, slash + 1).c_str(), 0, nullptr)) {
                state = State::Loading;
            } else {
                archive.reset();
            }
            break;
        case State::Loading: {
            const int result = archive->setRes();
            if (result > 0) {
                break;
            }
            if (result == 0) {
                create();
            } else {
                DuskLog.warn("Showcase: cannot load {}", name);
            }
            at = 0;
            state = State::Showing;
            [[fallthrough]];
        }
        case State::Showing:
            if (at < steps && !items.empty()) {
                show();
                at++;
                break;
            }
            at = 0;
            state = State::Leaving;
            break;
        case State::Leaving:
            if (!items.empty() && ++at < StepsBeforeFree) {
                break;
            }
            items.clear();
            if (heap) {
                mDoExt_destroySolidHeap(heap);
                heap = nullptr;
            }
            archive.reset();
            state = State::Next;
            break;
        }
        return true;
    }
};

// ---------------------------------------------------------------- effects

class Effects : public Show {
    static constexpr size_t AtOnce = 40;
    static constexpr int Steps = 60;

    dPa_control_c* control = g_dComIfG_gameInfo.play.getParticle();
    JPAEmitterManager* emitterManager = dPa_control_c::getEmitterManager();
    JPAResourceManager* const ofScene = emitterManager->getResourceManager(u8(1));
    int scene = -1;  // the common ones first, and then those of the files Pscene000.jpc to Pscene254.jpc
    mDoDvdThd_toMainRam_c* command = nullptr;
    void* file = nullptr;
    JKRSolidHeap* heap = nullptr;
    std::vector<u16> ids;
    std::vector<JPABaseEmitter*> emitters;
    size_t next = 0, count = 0;
    int at = 0;

    void collect(JPAResourceManager* resources) {
        ids.clear();
        next = 0;
        for (u16 i = 0; i < resources->resRegNum; i++) {
            ids.push_back(resources->pResAry[i]->getUsrIdx());
        }
        count += ids.size();
    }

    void start() {
        const cXyz position = player_position();
        for (size_t i = 0; i < AtOnce && next < ids.size(); i++, next++) {
            static const GXColor color = {200, 180, 160, 255};
            JPABaseEmitter* emitter = control->setNormal(ids[next], &position, nullptr, nullptr, nullptr, 0xFF, nullptr, -1, &color, &color,
                                                         nullptr, 1.0f);
            if (emitter) {
                emitters.push_back(emitter);
                emitter->becomeImmortalEmitter();
            }
        }
    }

    void end() {
        for (JPABaseEmitter* emitter : emitters) {
            emitter->quitImmortalEmitter();
            emitter->setEmitterCallBackPtr(nullptr);
            emitter->setParticleCallBackPtr(nullptr);
            emitterManager->forceDeleteEmitter(emitter);
        }
        emitters.clear();
    }

    void leave() {
        emitterManager->pResMgrAry[1] = ofScene;
        if (heap) {
            mDoExt_destroySolidHeap(heap);
            heap = nullptr;
        }
        if (file) {
            JKRFree(file);
            file = nullptr;
        }
    }

    void enter() {
        heap = mDoExt_createSolidHeapFromGame(0, 0);
        auto* resources = JKR_NEW_ARGS (heap, 0) JPAResourceManager(file, heap);
        resources->swapTexture(mDoGph_gInf_c::getFrameBufferTimg(), "dummy");
        emitterManager->pResMgrAry[1] = resources;
        collect(resources);
        mDoExt_adjustSolidHeap(heap);
    }

public:
    Effects() { collect(emitterManager->getResourceManager(u8(0))); }

    bool step() override {
        if (command) {
            if (command->sync()) {
                file = command->getMemAddress();
                command->destroy();
                command = nullptr;
                enter();
            }
            return true;
        }
        if (at == 0 && next < ids.size()) {
            start();
        }
        if (!emitters.empty()) {
            if (++at == Steps) {
                end();
            }
            return true;
        }
        if (at != 0 && ++at < Steps + StepsBeforeFree) {
            return true;
        }
        at = 0;
        if (next < ids.size()) {
            return true;
        }
        leave();
        while (++scene < 255) {
            char path[32];
            std::snprintf(path, sizeof path, "/res/Particle/Pscene%03d.jpc", scene);
            if (DVDConvertPathToEntrynum(path) >= 0) {
                command = mDoDvdThd_toMainRam_c::create(path, 0, mDoExt_getGameHeap());
                return true;
            }
        }
        DuskLog.info("Showcase: {} effects", count);
        return false;
    }
};

// ---------------------------------------------------------------- screens

/** The screens of one archive, in the ways that the game changes them. */
class ScreensOfArchive : public dDlst_base_c {
    std::vector<std::unique_ptr<J2DScreen>> screens;
    std::vector<const ResTIMG*> images;
    size_t nextImage = 0;
    int way = 0;

    // The first two ways leave the colors alone. After those come all of these, first with one texture, then with two.
    static constexpr int Clear = 1, Colors = 2, Corners = 4, All = 8, FirstWays = 2, Ways = FirstWays + 2 * All;

    void change(J2DPane* pane) {
        const int bits = way < FirstWays ? way : (way - FirstWays) % All;
        const bool colors = (bits & Colors) != 0, two = way >= FirstWays + All, all = way >= FirstWays;
        pane->show();
        pane->setAlpha((bits & Clear) != 0 ? 128 : 255);
        const JUtility::TColor black = colors ? JUtility::TColor(20, 10, 0, 0) : JUtility::TColor(0, 0, 0, 0);
        const JUtility::TColor white = colors ? JUtility::TColor(250, 200, 100, 255) : JUtility::TColor(255, 255, 255, 255);
        switch (pane->getTypeID()) {
        case 18: {
            auto* picture = static_cast<J2DPicture*>(pane);
            if (picture->getTextureCount() != 0 && picture->getTexture(0) && way == 0) {
                images.push_back(picture->getTexture(0)->getTexInfo());
            }
            if (all) {
                picture->setBlackWhite(black, white);
                picture->setCornerColor((bits & Corners) != 0 ? JUtility::TColor(200, 220, 240, 200) : JUtility::TColor(255, 255, 255, 255));
            }
            if (two && picture->getTextureCount() == 1 && !images.empty()) {
                picture->append(images[nextImage++ % images.size()], 0.5f);
            }
            break;
        }
        case 17:
            if (all) {
                static_cast<J2DWindow*>(pane)->setBlackWhite(black, white);
            }
            break;
        case 19:
            if (all) {
                static_cast<J2DTextBox*>(pane)->setBlackWhite(black, white);
            }
            static_cast<J2DTextBox*>(pane)->setString("ABC");
            break;
        }
        for (JSUTree<J2DPane>* child = pane->getFirstChild(); child != nullptr; child = child->getNextChild()) {
            change(child->getObject());
        }
    }

public:
    explicit ScreensOfArchive(JKRArchive* archive) {
        for (int i = 0; i < archive->countDirectory(); i++) {
            const JKRArchive::SDIDirEntry& node = archive->mNodes[i];
            for (u32 file = node.first_file_index, j = 0; j < node.num_entries; j++, file++) {
                if (!archive->isFileEntry(file)) {
                    continue;
                }
                const std::string name = archive->mStringTable + (archive->findIdxResource(file)->type_flags_and_name_offset & 0xFFFFFF);
                if (name.size() > 4 && name.substr(name.size() - 4) == ".blo") {
                    auto screen = std::make_unique<J2DScreen>();
                    if (screen->setPriority(name.c_str(), 0x20000, archive)) {
                        screens.push_back(std::move(screen));
                    } else {
                        DuskLog.warn("Showcase: cannot make {}", name);
                    }
                }
            }
        }
    }

    size_t size() const { return screens.size(); }

    bool next() {
        if (way == Ways) {
            return false;
        }
        for (auto& screen : screens) {
            change(screen.get());
        }
        dComIfGd_set2DOpa(this);
        way++;
        return true;
    }

    void draw() override {
        for (auto& screen : screens) {
            screen->draw(0.0f, 0.0f, dComIfGp_getCurrentGrafPort());
        }
    }
};

class Screens : public Show {
    std::deque<std::string> paths = read_lines("screens.txt");
    mDoDvdThd_mountXArchive_c* command = nullptr;
    JKRArchive* archive = nullptr;
    std::unique_ptr<ScreensOfArchive> screens;
    int wait = 0;

public:
    bool step() override {
        if (command) {
            if (!command->sync()) {
                return true;
            }
            archive = command->getArchive();
            command->destroy();
            command = nullptr;
            if (archive) {
                screens = std::make_unique<ScreensOfArchive>(archive);
                DuskLog.info("Showcase: {} screens", screens->size());
            }
            wait = 0;
            return true;
        }
        if (screens) {
            if (!screens->next() && ++wait == StepsBeforeFree) {
                screens.reset();
                archive->unmount();
                archive = nullptr;
            }
            return true;
        }
        if (paths.empty()) {
            return false;
        }
        DuskLog.info("Showcase: {}", paths.front());
        command = mDoDvdThd_mountXArchive_c::create(paths.front().c_str(), 0, JKRArchive::MOUNT_ARAM, nullptr);
        paths.pop_front();
        return true;
    }
};

std::unique_ptr<Show> s_show;
std::deque<std::string> s_later;

std::unique_ptr<Show> make(const std::string& what) {
    if (what == "models") {
        return std::make_unique<Models>();
    }
    if (what == "effects") {
        return std::make_unique<Effects>();
    }
    if (what == "screens") {
        return std::make_unique<Screens>();
    }
    return nullptr;
}

}  // namespace

void vita::showcase::start(const std::string& what) {
    s_later.push_back(what);
}

void vita::showcase::draw() {
    if (!s_show && !s_later.empty()) {
        s_show = make(s_later.front());
        s_later.pop_front();
    }
    if (s_show && !s_show->step()) {
        s_show.reset();
        DuskLog.info("Showcase: done");
    }
}

#else

void vita::showcase::start(const std::string&) {}

#endif
