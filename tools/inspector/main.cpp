#include "connection.hpp"

#include <CPPFX/CPPFX.hpp>
#ifdef RONIN_INSPECTOR_FONTCONFIG
#include <fontconfig/fontconfig.h>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <map>
#include <numeric>
#include <string_view>
#include <unistd.h>
#include <vector>

using nlohmann::json;
using namespace CPPFX;

namespace {
constexpr float contentY = 52;
// Match the Konsole profile's 14-point Iosevka Nerd Font Mono at 96 logical DPI.
constexpr float terminalFontPixels = 14.0f * 96.0f / 72.0f;
constexpr int pageSize = 12;
const json emptyObject = json::object();
const json emptyArray = json::array();

const json& item(const json& object, std::string_view key,
                 const json& fallback = emptyObject)
{
    auto found = object.find(key);
    return found == object.end() ? fallback : *found;
}

std::string display(const json& value)
{
    if (value.is_array())
    {
        std::string text;
        for (const auto& part : value)
        {
            if (!text.empty())
                text += ", ";
            text += display(part);
        }
        return "(" + text + ")";
    }
    if (value.is_number())
    {
        char text[32];
        std::snprintf(text, sizeof(text), "%.6g", value.get<double>());
        return text;
    }
    if (value.is_string())
        return value.get<std::string>();
    if (value.is_boolean())
        return value.get<bool>() ? "Yes" : "No";
    return "—";
}

CPPFX::Font loadTerminalFont()
{
    CPPFX::Font font(terminalFontPixels);
    font.SetSpacing(0);
#ifdef RONIN_INSPECTOR_FONTCONFIG
    auto* pattern = FcNameParse(reinterpret_cast<const FcChar8*>("Iosevka Nerd Font Mono:style=Regular"));
    if (!pattern)
        return font;

    FcConfigSubstitute(nullptr, pattern, FcMatchPattern);
    FcDefaultSubstitute(pattern);
    FcResult result;
    auto* match = FcFontMatch(nullptr, pattern, &result);
    FcPatternDestroy(pattern);
    if (!match)
        return font;

    FcChar8* file = nullptr;
    std::string path;
    if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch)
        path = reinterpret_cast<const char*>(file);
    FcPatternDestroy(match);

    if (!path.empty())
    {
        try
        {
            font.AddCharset("—°");
            font.SetLoadSize(static_cast<int>(std::lround(terminalFontPixels)));
            font.LoadFont(path);
        }
        catch (const std::exception& error)
        {
            std::fprintf(stderr, "Ronin Inspector font: %s\n", error.what());
        }
    }
#endif
    return font;
}

template<class Field>
class InspectorField : public Field
{
public:
    static std::string GetClassID() { return "Inspector" + Field::GetClassID(); }
    InspectorField() : Item(GetClassID()) {}

    void DrawMyself(float elapsed) const override
    {
        Field::DrawMyself(0.75f);
        if (!this->IsFocused() || std::fmod(elapsed, 1.0f) >= 0.5f || this->IsTextEmpty())
            return;

        std::string prefix = this->firstVisible ? "..." : "";
        prefix += this->ShownFromTo(this->firstVisible, this->caretPosition);
        const auto atlas = this->font.GetFont();
        const float scale = this->font.GetFontSize() / atlas.baseSize;
        float advance = 0;
        for (const char* character = prefix.c_str(); *character;)
        {
            int bytes;
            const int index = GetGlyphIndex(atlas, GetCodepointNext(character, &bytes));
            const auto& glyph = atlas.glyphs[index];
            const float width = glyph.advanceX ? glyph.advanceX : atlas.recs[index].width;
            advance += width * scale + this->font.GetSpacing();
            character += bytes;
        }

        const float left = this->xAnchor + this->GetTextMargin();
        const float x = left + std::min(advance, this->GetEditWidth());
        const float height = this->font.GetFontSize();
        const float top = this->yAnchor + (this->height - height) / 2;
        DrawLineV({x, top}, {x, top + height}, this->font.colour.GetColour());
    }
};

class ConsoleOutput : public Item
{
public:
    static std::string GetClassID() { return "ConsoleOutput"; }
    ConsoleOutput() : Item(GetClassID()), font(terminalFontPixels) { LetClicksThrough(); }
    void setFont(const CPPFX::Font& value) { font = value; }
    std::deque<std::string> lines;
    int offset = 0;

    void DoFocusAction(float) override { Defocus(); }

    void DrawMyself(float) const override
    {
        const int visible = std::max(1, static_cast<int>(height / lineHeight()));
        int end = std::clamp(static_cast<int>(lines.size()) - offset, 0, static_cast<int>(lines.size()));
        int first = std::max(0, end - visible);
        BeginScissorMode(static_cast<int>(xAnchor), static_cast<int>(yAnchor),
                         static_cast<int>(width), static_cast<int>(height));
        for (int i = first; i < end; ++i)
            font.DrawText(lines[static_cast<size_t>(i)], xAnchor, yAnchor + (i - first) * lineHeight());
        EndScissorMode();
    }

    void DoHoverAction(float, Vector2) override
    {
        scroll(static_cast<int>(GetMouseWheelMove() * 3));
    }

    void scroll(int amount)
    {
        const int visible = std::max(1, static_cast<int>(height / lineHeight()));
        offset = std::clamp(offset + amount, 0, std::max(0, static_cast<int>(lines.size()) - visible));
    }

private:
    float lineHeight() const { return std::ceil(font.GetFontSize()) + 3; }
    CPPFX::Font font;
};

class FramePlot : public Item
{
public:
    static std::string GetClassID() { return "FramePlot"; }
    FramePlot() : Item(GetClassID()) { LetClicksThrough(); }
    std::vector<double> samples;

    void DoFocusAction(float) override { Defocus(); }

    void DrawMyself(float) const override
    {
        if (samples.size() < 2)
            return;
        const double ceiling = std::max(1.0, *std::ranges::max_element(samples));
        Vector2 previous{xAnchor, yAnchor + height};
        for (size_t i = 0; i < samples.size(); ++i)
        {
            Vector2 point{xAnchor + width * static_cast<float>(i) / static_cast<float>(samples.size() - 1),
                          yAnchor + height * static_cast<float>(1 - samples[i] / ceiling)};
            if (i)
                DrawLineV(previous, point, BLACK);
            previous = point;
        }
    }
};

enum Panel { CameraPanel, EntitiesPanel, LightsPanel, RendererPanel, MapPanel, PerformancePanel, ConsolePanel, PanelCount };

struct EditState
{
    std::uint64_t seq = 0;
    bool waitSnapshot = false;
};

struct NumberRow
{
    Panel panel;
    std::string group, key;
    HBox* row;
    std::vector<NumericField*> fields;
    std::string target;
    bool dirty = false;
    EditState pending;
};

struct Toggle
{
    Panel panel;
    std::string group, key;
    CheckBox* widget;
    EditState pending;
};

class Inspector
{
public:
    explicit Inspector(std::string socket) : terminalFont(loadTerminalFont()), connection(std::move(socket))
    {
        constexpr std::array titles{"Camera", "Entities", "Lights", "Renderer", "Map", "Performance", "Console"};
        auto* navigation = gui.AddHBox();
        navigation->SetXY(12, 10);
        navigation->SetHeight(0);
        navigation->alignment.SetAlignment(Alignment::CENTRE_LEFT);
        navigation->SetPadding(6);
        for (int i = 0; i < PanelCount; i++)
        {
            button(navigation, titles[static_cast<size_t>(i)], [this, i] { show(static_cast<Panel>(i)); });
            panels[static_cast<size_t>(i)] = gui.AddVBox();
            panels[static_cast<size_t>(i)]->SetXY(12, contentY);
            panels[static_cast<size_t>(i)]->SetPadding(4);
            panels[static_cast<size_t>(i)]->alignment.SetAlignment(Alignment::TOP_LEFT);
        }

        buildCamera();
        buildEntities();
        buildLights();
        buildRenderer();
        buildMap();
        buildPerformance();
        buildConsole();
        show(CameraPanel);
    }

    ~Inspector() { gui.Close(); }

    void frame()
    {
        connection.poll([this](json message) { receive(std::move(message)); });
        if (!connection.connected() && ready)
        {
            ready = false;
            snapshot = json::object();
            for (auto& field : numbers)
            {
                field.pending = {};
                field.dirty = false;
            }
            for (auto& toggle : toggles)
                toggle.pending = {};
            shadingPending = {};
            append("Inspector: connection closed");
            refresh();
        }

        if (active == ConsolePanel)
        {
            if (commandInput->IsFocused())
            {
                if (IsKeyPressed(KEY_UP) && historyIndex > 0)
                    commandInput->SetText(history[--historyIndex]);
                if (IsKeyPressed(KEY_DOWN) && historyIndex < history.size())
                {
                    ++historyIndex;
                    if (historyIndex == history.size())
                        commandInput->SetText(historyDraft);
                    else
                        commandInput->SetText(history[historyIndex]);
                }
                if (historyIndex == history.size())
                    historyDraft = commandInput->GetText();
            }
            output->SetWidth(static_cast<float>(GetScreenWidth() - 24));
            output->SetHeight(static_cast<float>(std::max(160, GetScreenHeight() - 134)));
        }

        BeginDrawing();
        ClearBackground(RAYWHITE);
        Camera2D camera{};
        camera.zoom = 1;
        BeginMode2D(camera);
        gui.DoUI(camera);
        EndMode2D();
        EndDrawing();
    }

private:
    CPPFX::Font terminalFont;
    GUI gui;
    Connection connection;
    bool ready = false;
    Panel active = CameraPanel;
    json snapshot = json::object();
    std::array<VBox*, PanelCount> panels{};
    std::deque<NumberRow> numbers;
    std::deque<Toggle> toggles;

    Item* foregroundPicker = nullptr;
    SearchableDropDown* entityPicker = nullptr;
    DropDown<std::string>* lightPicker = nullptr;
    DropDown<int>* shading = nullptr;
    EditState shadingPending;
    std::map<std::string, std::string> entityChoices, lightChoices;
    std::string lastEntitySelection = "0", lightSelection = "0";
    int entityPage = 0, definitionPage = 0;
    Button *removeEntity = nullptr, *removeLight = nullptr, *placeLight = nullptr, *aimLight = nullptr;
    Label *entityPageLabel = nullptr, *definitionPageLabel = nullptr;

    std::array<Label*, 4> cameraLabels{}, entityLabels{}, performanceLabels{};
    std::array<Label*, 10> mapLabels{};
    List<std::string>* definitions = nullptr;
    TextField* pathInput = nullptr;
    FramePlot* plot = nullptr;

    ConsoleOutput* output = nullptr;
    TextField* commandInput = nullptr;
    CheckBox* autoScroll = nullptr;
    std::deque<std::string> history;
    size_t historyIndex = 0;
    std::string historyDraft;

    void useTerminalFont(CPPFX::Font& font)
    {
        font.SetFontSize(terminalFont.GetFontSize());
        font.SetSpacing(terminalFont.GetSpacing());
        if (!terminalFont.IsDefaultFont())
            font.SetFont(terminalFont.GetFont());
    }

    void useInputFont(TextField* widget)
    {
        useTerminalFont(widget->font);
        useTerminalFont(widget->promptFont);
    }

    Button* button(Box* parent, const std::string& label, std::function<void()> callback)
    {
        Button* widget = gui.AddButton();
        useTerminalFont(widget->font);
        widget->SetText(label);
        widget->FitToText();
        widget->SetWidth(std::ceil(widget->GetWidth()) + 4);
        widget->SetHeight(28);
        widget->onClick.Set(std::move(callback));
        parent->AddItem(widget);
        return widget;
    }

    Label* label(Box* parent, const std::string& value = "", float width = 730)
    {
        Label* widget = gui.AddLabel();
        useTerminalFont(widget->font);
        widget->DoNotExpandToTextAutomatically();
        widget->alignment.SetAlignment(Alignment::CENTRE_LEFT);
        widget->SetWidth(width);
        widget->SetHeight(24);
        widget->SetText(value);
        parent->AddItem(widget);
        return widget;
    }

    TextField* input(Box* parent, const std::string& prompt, float width)
    {
        TextField* widget = gui.AddItem<InspectorField<TextField>>();
        useInputFont(widget);
        widget->DoNotExpandToTextAutomatically();
        widget->SetPromptText(prompt);
        widget->SetWidth(width);
        widget->SetHeight(32);
        parent->AddItem(widget);
        return widget;
    }

    HBox* horizontal(Box* parent)
    {
        HBox* row = gui.AddHBox();
        row->SetHeight(0);
        row->SetPadding(6);
        row->alignment.SetAlignment(Alignment::CENTRE_LEFT);
        parent->AddItem(row);
        return row;
    }

    template<typename T>
    void configurePicker(DropDown<T>* picker, Box* parent, float width)
    {
        useTerminalFont(picker->font);
        picker->DoNotExpandToTextAutomatically();
        picker->SetWidth(width);
        picker->SetHeight(30);
        picker->list.SetItemInListHeight(27);
        picker->SetPriority(1);
        picker->onFocus.Set([this, picker]
        {
            if (!picker->IsFocused() || foregroundPicker == picker)
                return;
            if (foregroundPicker)
                foregroundPicker->SetPriority(1);
            // CPPFX draws lower priority values last and hit-tests them first.
            picker->SetPriority(0);
            foregroundPicker = picker;
            gui.SortOrder();
        });
        parent->AddItem(picker);
    }

    NumericField* numericField(Box* parent, float width, float minimum, float maximum, int decimals = 6)
    {
        auto* widget = gui.AddItem<InspectorField<NumericField>>();
        useInputFont(widget);
        widget->DoNotExpandToTextAutomatically();
        widget->SetWidth(width);
        widget->SetHeight(32);
        widget->numberFormat.SetPrecision(decimals);
        widget->numberFormat.SetTrailingZeros(NumberFormat::TRIM);
        widget->SetLowerBound(minimum);
        widget->SetUpperBound(maximum);
        parent->AddItem(widget);
        return widget;
    }

    void number(Panel panel, Box* parent, std::string group, std::string key, const std::string& title,
                int components = 1, float minimum = -1e8f, float maximum = 1e8f, int decimals = 6)
    {
        auto* row = horizontal(parent);
        numbers.push_back({panel, std::move(group), std::move(key), row, {}, {}, false, {}});
        NumberRow& binding = numbers.back();
        label(row, title, 180);
        for (int i = 0; i < components; ++i)
        {
            auto* widget = numericField(row, 118, minimum, maximum, decimals);
            widget->onChange.Set([&binding] { binding.dirty = true; });
            widget->onSubmit.Set([this, &binding] { apply(binding); });
            binding.fields.push_back(widget);
        }
        button(row, "Apply", [this, &binding] { apply(binding); });
    }

    void check(Panel panel, Box* parent, std::string group, std::string key, const std::string& title)
    {
        CheckBox* widget = gui.AddCheckBox();
        useTerminalFont(widget->font);
        widget->SetWidth(22);
        widget->SetHeight(22);
        widget->SetText(title);
        parent->AddItem(widget);
        toggles.push_back({panel, std::move(group), std::move(key), widget, {}});
        Toggle& binding = toggles.back();
        widget->onChange.Set([this, &binding]
        {
            if (!binding.pending.seq && !binding.pending.waitSnapshot)
                binding.pending.seq = change(binding.group, binding.key, binding.widget->IsPressed(), target(binding.group));
        });
    }

    void buildCamera()
    {
        auto* panel = panels[CameraPanel];
        number(CameraPanel, panel, "camera", "position", "Position X / Y / Z", 3);
        number(CameraPanel, panel, "camera", "yaw", "Yaw (degrees)");
        number(CameraPanel, panel, "camera", "pitch", "Pitch (degrees)");
        number(CameraPanel, panel, "camera", "fov", "Vertical FOV (degrees)");
        number(CameraPanel, panel, "camera", "speed", "Fly speed", 1, 0);
        check(CameraPanel, panel, "camera", "collision", "Collision enabled");
        for (auto& entry : cameraLabels)
            entry = label(panel);
        button(panel, "Copy camera position", [this]
        {
            const json& position = item(item(snapshot, "camera"), "position");
            if (position.is_array() && position.size() == 3)
            {
                std::string coordinates = display(position[0]) + " " + display(position[1]) + " " + display(position[2]);
                SetClipboardText(coordinates.c_str());
            }
        });
    }

    void buildEntities()
    {
        auto* panel = panels[EntitiesPanel];
        auto* browse = horizontal(panel);
        entityPicker = gui.AddSearchableDropDown();
        useInputFont(&entityPicker->searchArea);
        configurePicker(entityPicker, browse, 285);
        entityPicker->onChange.Set([this]
        {
            auto id = entityPicker->GetCurrentValue();
            if (!id.empty())
                send({{"op", "select"}, {"id", id}});
        });
        button(browse, "Previous", [this] { --entityPage; refresh(); });
        button(browse, "Next", [this] { ++entityPage; refresh(); });
        entityPageLabel = label(browse, "", 180);

        auto* actions = horizontal(panel);
        button(actions, "Deselect", [this] { send({{"op", "select"}, {"id", "0"}}); });
        button(actions, "Spawn teapot", [this] { send({{"op", "spawn"}, {"model", "teapot"}}); });
        button(actions, "Spawn cube", [this] { send({{"op", "spawn"}, {"model", "cube"}}); });
        removeEntity = button(actions, "Remove", [this] { send({{"op", "removeEntity"}, {"id", target("entity")}}); });
        for (auto& entry : entityLabels)
            entry = label(panel);
        number(EntitiesPanel, panel, "entity", "position", "Position X / Y / Z", 3);
        number(EntitiesPanel, panel, "entity", "rotation", "Rotation (degrees)", 3);
        number(EntitiesPanel, panel, "entity", "rotationSpeed", "Rotation speed (deg/s)", 3);
        number(EntitiesPanel, panel, "entity", "scale", "Scale", 1, 0);
        number(EntitiesPanel, panel, "entity", "specular", "Specular strength", 1, 0, 1);
        number(EntitiesPanel, panel, "entity", "shininess", "Shininess", 1, 0, 1000);
        auto* flags = horizontal(panel);
        check(EntitiesPanel, flags, "entity", "pickable", "Pickable");
        check(EntitiesPanel, flags, "entity", "worldTexture", "World-space texture coordinates");
    }

    void buildLights()
    {
        auto* panel = panels[LightsPanel];
        auto* browse = horizontal(panel);
        lightPicker = gui.AddDropDown<std::string>();
        configurePicker(lightPicker, browse, 245);
        lightPicker->onChange.Set([this]
        {
            auto id = lightPicker->GetCurrentValue();
            if (!id.empty())
            {
                lightSelection = id;
                refresh();
            }
        });
        removeLight = button(browse, "Remove", [this] { send({{"op", "removeLight"}, {"id", lightSelection}}); });
        button(browse, "Clear lights", [this] { command("light clear"); });
        button(browse, "Reset lighting", [this] { command("light reset"); });

        auto* placement = horizontal(panel);
        auto* type = gui.AddDropDown<std::string>();
        configurePicker(type, placement, 150);
        type->AddItem("Point", "point");
        type->AddItem("Spot", "spot");
        type->AddItem("Directional", "directional");
        type->SetCurrent("Point");

        auto* offset = gui.AddDropDown<std::string>();
        configurePicker(offset, placement, 140);
        for (const auto& direction : {"here", "ahead", "right", "left", "above", "below"})
            offset->AddItem(direction);
        offset->SetCurrent("here");
        auto* distance = numericField(placement, 124, 0, 1e8f);
        distance->SetValue(5);

        auto expression = [offset, distance]
        {
            std::string position = offset->GetCurrentValue();
            if (position != "here")
                position += " " + display(distance->GetValue());
            return position;
        };
        button(placement, "Add", [this, type, offset, expression]
        {
            std::string selected = type->GetCurrentValue();
            std::string position = offset->GetCurrentValue();
            if (selected == "spot" && position != "here" && position != "ahead")
            {
                append("Inspector: use here or ahead when adding a spot light");
                return;
            }
            command("light add " + selected + " " + (selected == "directional" ? "forward" : expression()));
        });
        placeLight = button(placement, "Place selected", [this, expression] { command("light position " + lightSelection + " " + expression()); });

        auto* aiming = horizontal(panel);
        auto* direction = gui.AddDropDown<std::string>();
        configurePicker(direction, aiming, 178);
        for (const auto& heading : {"forward", "backward", "right", "left", "up", "down"})
            direction->AddItem(heading);
        direction->SetCurrent("forward");
        aimLight = button(aiming, "Aim selected", [this, direction] { command("light direction " + lightSelection + " " + direction->GetCurrentValue()); });
        check(LightsPanel, aiming, "light", "enabled", "Enabled");
        check(LightsPanel, aiming, "renderer", "lights", "Light visualization");
        number(LightsPanel, panel, "light", "position", "Position X / Y / Z", 3);
        number(LightsPanel, panel, "light", "direction", "Ray direction X / Y / Z", 3);
        number(LightsPanel, panel, "light", "color", "Light RGB", 3, 0, 255, 0);
        number(LightsPanel, panel, "light", "intensity", "Intensity", 1, 0, 1000);
        number(LightsPanel, panel, "light", "range", "Range", 1, 0);
        number(LightsPanel, panel, "light", "cone", "Inner / outer (degrees)", 2, 0, 90);
        number(LightsPanel, panel, "ambient", "color", "Ambient RGB", 3, 0, 255, 0);
        number(LightsPanel, panel, "ambient", "intensity", "Ambient intensity", 1, 0, 1000);
    }

    static constexpr std::array shadingNames{"Unlit", "Flat", "Gouraud", "Phong"};

    void buildRenderer()
    {
        auto* panel = panels[RendererPanel];
        auto* execution = horizontal(panel);
        label(execution, "Shading", 130);
        shading = gui.AddDropDown<int>();
        configurePicker(shading, execution, 180);

        for (int i = 0; i < static_cast<int>(shadingNames.size()); ++i)
            shading->AddItem(shadingNames[static_cast<size_t>(i)], i);

        shading->SetCurrent(shadingNames[1]);
        shading->onChange.Disarm();

        shading->onChange.Set([this]
        {
            if (!shadingPending.seq && !shadingPending.waitSnapshot)
                shadingPending.seq = change("renderer", "shading", shading->GetCurrentValue());
        });
        check(RendererPanel, execution, "renderer", "simd", "SIMD");
        check(RendererPanel, execution, "renderer", "threads", "Multithreading");
        check(RendererPanel, execution, "renderer", "vsync", "VSync");

        auto* visibility = horizontal(panel);
        check(RendererPanel, visibility, "renderer", "frustum", "Frustum culling");
        check(RendererPanel, visibility, "renderer", "backface", "Backface culling");
        check(RendererPanel, visibility, "renderer", "wireframe", "Wireframe");
        check(RendererPanel, visibility, "renderer", "fog", "Fog enabled");

        auto* debug = horizontal(panel);
        check(RendererPanel, debug, "renderer", "aabb", "AABBs");
        check(RendererPanel, debug, "renderer", "rays", "Rays");
        check(RendererPanel, debug, "renderer", "hud", "Debug HUD");
        check(RendererPanel, debug, "renderer", "tiles", "Worker tiles");
        check(RendererPanel, debug, "renderer", "lights", "Light visualization");

        number(RendererPanel, panel, "renderer", "workers", "Worker count", 1, 1, 16, 0);
        number(RendererPanel, panel, "renderer", "resolution", "Render width / height", 2, 1, 65535, 0);
        number(RendererPanel, panel, "renderer", "fogDistance", "Fog start / end", 2, 0);
        number(RendererPanel, panel, "renderer", "fogColor", "Fog RGB", 3, 0, 255, 0);
        number(RendererPanel, panel, "renderer", "skyTop", "Sky top RGB", 3, 0, 255, 0);
        number(RendererPanel, panel, "renderer", "skyBottom", "Sky bottom RGB", 3, 0, 255, 0);
    }

    void buildMap()
    {
        auto* panel = panels[MapPanel];
        auto* actions = horizontal(panel);
        pathInput = input(actions, "OBJ or LVL path", 325);
        auto map = [this](const std::string& action)
        {
            send({{"op", "map"}, {"action", action}, {"path", pathInput->GetText()}});
        };
        button(actions, "Load map", [map] { map("loadMap"); });
        button(actions, "Load level", [map] { map("loadLevel"); });
        button(actions, "Save level", [map] { map("saveLevel"); });
        for (auto& entry : mapLabels)
            entry = label(panel);

        auto* browse = horizontal(panel);
        button(browse, "Previous", [this] { --definitionPage; refresh(); });
        button(browse, "Next", [this] { ++definitionPage; refresh(); });
        definitionPageLabel = label(browse, "", 420);
        definitions = gui.AddList<std::string>();
        useTerminalFont(definitions->font);
        definitions->SetWidth(730);
        definitions->SetHeight(115);
        definitions->SetPadding(3);
        definitions->LetClicksThrough();
        panel->AddItem(definitions);
    }

    void buildPerformance()
    {
        auto* panel = panels[PerformancePanel];
        for (auto& entry : performanceLabels)
        {
            entry = label(panel, "", 730);
            entry->SetHeight(58);
        }
        plot = gui.AddItem<FramePlot>();
        plot->SetWidth(730);
        plot->SetHeight(150);
        panel->AddItem(plot);
    }

    void buildConsole()
    {
        auto* panel = panels[ConsolePanel];
        auto* commandRow = horizontal(panel);
        commandInput = input(commandRow, "Ronin console command", 550);
        commandInput->onSubmit.Set([this] { executeInput(); });
        button(commandRow, "Execute", [this] { executeInput(); });
        auto* actions = horizontal(panel);
        button(actions, "Clear", [this] { output->lines.clear(); output->offset = 0; });
        button(actions, "Copy output", [this]
        {
            std::string text;
            for (const auto& line : output->lines)
                text += line + '\n';
            SetClipboardText(text.c_str());
        });
        autoScroll = gui.AddCheckBox();
        useTerminalFont(autoScroll->font);
        autoScroll->SetText("Auto-scroll");
        autoScroll->SetWidth(22);
        autoScroll->SetHeight(22);
        autoScroll->SetPressed(true);
        actions->AddItem(autoScroll);
        output = gui.AddItem<ConsoleOutput>();
        output->setFont(terminalFont);
        panel->AddItem(output);
    }

    void show(Panel panel)
    {
        active = panel;
        for (int i = 0; i < PanelCount; ++i)
        {
            bool visible = i == panel;
            auto* box = panels[static_cast<size_t>(i)];
            box->SetVisible(visible);
            box->SetInactive(!visible);
        }
        refresh();
    }

    std::uint64_t send(json request)
    {
        auto seq = connection.send(std::move(request));
        if (!seq)
            append("Inspector: no connection or request queue is full");
        return seq;
    }

    std::uint64_t change(const std::string& group, const std::string& key, json value, const std::string& id = {})
    {
        return send({{"op", "set"}, {"group", group}, {"key", key}, {"id", id}, {"value", std::move(value)}});
    }

    void command(const std::string& value)
    {
        if (!value.empty())
            send({{"op", "console"}, {"command", value}});
    }

    void executeInput()
    {
        std::string value = commandInput->GetText();
        if (value.empty())
            return;
        if (history.empty() || history.back() != value)
        {
            history.push_back(value);
            if (history.size() > 128)
                history.pop_front();
        }
        historyIndex = history.size();
        historyDraft.clear();
        command(value);
        commandInput->ClearText();
    }

    void append(std::string line)
    {
        if (output->lines.size() >= 800)
            output->lines.pop_front();
        output->lines.push_back(std::move(line));
        if (autoScroll->IsPressed())
            output->offset = 0;
        else if (output->offset)
            output->scroll(1);
    }

    std::string target(const std::string& group) const
    {
        if (group == "entity")
            return snapshot.value("selection", std::string("0"));
        if (group == "light")
            return lightSelection;
        return {};
    }

    const json& group(const std::string& name) const
    {
        if (name != "entity" && name != "light")
            return item(snapshot, name);

        auto id = target(name);
        const auto& list = item(snapshot, name == "entity" ? "entities" : "lights", emptyArray);
        for (const auto& entry : list)
            if (item(entry, "id") == id)
                return entry;
        return emptyObject;
    }

    void apply(NumberRow& row)
    {
        if (!ready || row.pending.seq || row.pending.waitSnapshot || target(row.group) != row.target)
            return;
        json values = json::array();
        for (auto* field : row.fields)
        {
            field->onChange.Disarm();
            values.push_back(field->GetValue());
        }
        json value = row.fields.size() == 1 ? values[0] : values;
        row.pending.seq = change(row.group, row.key, std::move(value), row.target);
        row.dirty = !row.pending.seq;
    }

    void receive(json message)
    {
        if (message.value("type", "") == std::string_view{"snapshot"})
        {
            snapshot = std::move(message);
            ready = true;
            for (auto& field : numbers)
                field.pending.waitSnapshot = false;
            for (auto& toggle : toggles)
                toggle.pending.waitSnapshot = false;
            shadingPending.waitSnapshot = false;
            refresh();
        }
        else if (message.value("type", "") == std::string_view{"log"})
        {
            const std::string source = message.value("source", "");
            append((source == "console" ? "" : "[" + source + "] ") + message.value("text", ""));
        }
        else if (message.value("type", "") == std::string_view{"reply"})
        {
            auto sequence = message.value("seq", std::uint64_t{0});
            auto complete = [sequence](EditState& pending)
            {
                if (sequence && pending.seq == sequence)
                    pending = {0, true};
            };
            for (auto& field : numbers)
                complete(field.pending);
            for (auto& toggle : toggles)
                complete(toggle.pending);
            complete(shadingPending);
            if (!message.value("ok", false))
                append("Inspector: " + message.value("error", "Command failed"));
        }
    }

    template<typename Picker>
    void setChoices(Picker* picker, std::map<std::string, std::string>& current,
                    const std::map<std::string, std::string>& choices, const std::string& id)
    {
        if (current != choices)
        {
            for (const auto& [label, unused] : current)
                if (!choices.contains(label))
                    picker->RemoveItem(label);
            for (const auto& [label, value] : choices)
                if (!current.contains(label))
                    picker->AddItem(label, value);
            current = choices;
        }
        if (!picker->IsFocused())
        {
            auto selected = std::ranges::find_if(current, [&id](const auto& pair) { return pair.second == id; });
            if (selected == current.end())
                selected = std::ranges::find_if(current, [](const auto& pair) { return pair.second == "0"; });
            const std::string& label = selected->first;
            picker->SetCurrent(label);
            picker->onChange.Disarm();
        }
    }

    void refreshEntities()
    {
        const auto& list = item(snapshot, "entities", emptyArray);
        auto selected = target("entity");
        if (selected != lastEntitySelection)
        {
            for (size_t i = 0; i < list.size(); ++i)
                if (item(list[i], "id") == selected)
                    entityPage = static_cast<int>(i) / pageSize;
            lastEntitySelection = selected;
        }
        int pages = std::max(1, (static_cast<int>(list.size()) + pageSize - 1) / pageSize);
        entityPage = std::clamp(entityPage, 0, pages - 1);
        if (!entityPicker->IsFocused())
        {
            std::map<std::string, std::string> choices{{"— Select an entity —", "0"}};
            size_t begin = static_cast<size_t>(entityPage * pageSize);
            for (size_t i = begin; i < std::min(begin + pageSize, list.size()); ++i)
            {
                const auto& entry = list[i];
                std::string id = entry.value("id", "0");
                int slot = entry.value("slot", -1);
                std::string name = (slot >= 0 ? "#" + std::to_string(slot) + " " : "") +
                                   entry.value("name", "") + " (ID " + id + ")";
                choices.emplace(name, id);
            }
            setChoices(entityPicker, entityChoices, choices, selected);
        }
        entityPageLabel->SetText(std::to_string(entityPage + 1) + " / " + std::to_string(pages));
        const auto& entity = group("entity");
        removeEntity->SetInactive(active != EntitiesPanel || entity.value("slot", -1) < 0);
        entityLabels[0]->SetText(entity.empty() ? "No entity selected" :
            entity.value("name", "") + "  ID " + selected + "  Slot " + display(item(entity, "slot")));
        entityLabels[1]->SetText("Bounds min " + display(item(entity, "min")) + "   max " + display(item(entity, "max")));
        entityLabels[2]->SetText("Specular: " + (entity.contains("specular") ? display(entity["specular"]) : std::string("material/default")));
        entityLabels[3]->SetText("Shininess: " + (entity.contains("shininess") ? display(entity["shininess"]) : std::string("material/default")));
    }

    void refreshLights()
    {
        const auto& list = item(snapshot, "lights", emptyArray);
        std::map<std::string, std::string> choices{{"— Select a light —", "0"}};
        bool selectedPresent = false;
        for (const auto& entry : list)
        {
            auto id = entry.value("id", "0");
            auto name = entry.value("name", "");
            if (entry.value("default", false))
                name += " (default)";
            if (!entry.value("enabled", true))
                name += " (disabled)";
            choices.emplace(name + "  ID " + id, id);
            selectedPresent |= id == lightSelection;
        }
        if (!selectedPresent)
            lightSelection = list.empty() ? "0" : list.front().value("id", "0");
        if (!lightPicker->IsFocused())
            setChoices(lightPicker, lightChoices, choices, lightSelection);
        const auto& light = group("light");
        removeLight->SetInactive(active != LightsPanel || light.empty() || light.value("default", false));
        placeLight->SetInactive(!light.contains("position"));
        aimLight->SetInactive(!light.contains("direction"));
    }

    void refreshMap()
    {
        const auto& map = group("map");
        auto field = [&map](std::string_view name) { return display(item(map, name)); };
        mapLabels[0]->SetText("OBJ: " + field("obj"));
        mapLabels[1]->SetText("LVL: " + field("level"));
        mapLabels[2]->SetText("Vertices: " + field("vertices") + "   Triangles: " + field("triangles"));
        mapLabels[3]->SetText("Materials: " + field("materials") + "   Textures: " + field("textures"));
        mapLabels[4]->SetText("Bounds min " + field("min") + "   max " + field("max"));
        mapLabels[5]->SetText("Chunks: " + field("chunks") + "   Size: " + field("chunkSize") + "   Grid: " + field("chunkGrid"));
        mapLabels[6]->SetText("Collision grid: " + field("collisionGrid") + "   Cell size: " + field("collisionCellSize"));
        mapLabels[7]->SetText("Player start: " + field("start") + "   Yaw: " + field("startYaw") + "°");
        mapLabels[8]->SetText("Entities: " + field("entities") + "   Camera colliders: " + field("colliders"));
        const auto& list = item(map, "definitions", emptyArray);
        mapLabels[9]->SetText("Level entity definitions (" + std::to_string(list.size()) + ")");
        constexpr size_t definitionPageSize = 5;
        int pages = std::max(1, static_cast<int>((list.size() + definitionPageSize - 1) / definitionPageSize));
        definitionPage = std::clamp(definitionPage, 0, pages - 1);
        size_t begin = static_cast<size_t>(definitionPage) * definitionPageSize;
        std::vector<std::string> lines;
        for (size_t i = begin; i < std::min(list.size(), begin + definitionPageSize); ++i)
        {
            const auto& entry = list[i];
            lines.push_back(entry.value("name", "") + "  " + display(item(entry, "position")) + "  yaw " + display(item(entry, "yaw")) + "°");
        }
        if (definitions->GetItems() != lines)
        {
            while (definitions->GetSize())
                definitions->RemoveItem(static_cast<int>(definitions->GetSize() - 1));
            for (const auto& line : lines)
                definitions->AddItem(line);
        }
        definitionPageLabel->SetText(std::to_string(definitionPage + 1) + " / " + std::to_string(pages));
    }

    void refreshPerformance()
    {
        const auto& performance = group("performance");
        const auto& renderer = group("renderer");
        auto field = [&performance](std::string_view name) { return display(item(performance, name)); };
        auto samples = performance.value("history", std::vector<double>{});
        plot->samples = samples;
        double current = samples.empty() ? 0 : samples.back();
        performanceLabels[0]->SetText("FPS: " + display(current > 0 ? 1000 / current : 0) + "   Frame: " +
            display(current) + " ms   Update: " + field("update") + " ms\nRender: " + field("render") + " ms   Present: " + field("present") + " ms");
        performanceLabels[1]->SetText("Resolution: " + display(item(renderer, "resolution")) + "   Workers: " + display(item(renderer, "workers")) +
            "\nEntities: " + field("entities") + "   Culled: " + field("culledEntities") + "   Chunks: " + field("chunks") + "   Culled: " + field("culledChunks"));
        performanceLabels[2]->SetText("Triangles submitted: " + field("triangles") + "   Backfaces culled: " + field("backfaces") +
            "\nTrivial clip accepts: " + field("trivialClips"));
        if (samples.empty())
            performanceLabels[3]->SetText("Frame history: no samples");
        else
        {
            std::ranges::sort(samples);
            double mean = std::accumulate(samples.begin(), samples.end(), 0.0) / static_cast<double>(samples.size());
            size_t p99 = static_cast<size_t>(std::ceil(0.99 * static_cast<double>(samples.size()))) - 1;
            performanceLabels[3]->SetText("Last " + std::to_string(samples.size()) + " rendered frames (ms)\nMin: " +
                display(samples.front()) + "   Max: " + display(samples.back()) + "   Mean: " + display(mean) + "   P99: " + display(samples[p99]));
        }
    }

    void refresh()
    {
        if (active == EntitiesPanel)
            refreshEntities();
        else if (active == LightsPanel)
            refreshLights();
        else if (active == MapPanel)
            refreshMap();
        else if (active == PerformancePanel)
            refreshPerformance();
        else if (active == CameraPanel)
        {
            const auto& camera = group("camera");
            cameraLabels[0]->SetText("Forward " + display(item(camera, "forward")));
            cameraLabels[1]->SetText("Right " + display(item(camera, "right")));
            cameraLabels[2]->SetText("Up " + display(item(camera, "up")));
            cameraLabels[3]->SetText("Fly mode: " + (ready ? std::string(camera.value("collision", true) ? "Off" : "On") : "—") +
                "   Grounded: " + display(item(camera, "grounded")) + "   Colliders: " + display(item(camera, "colliders")));
        }

        for (auto& row : numbers)
        {
            if (row.panel != active)
                continue;
            const auto& data = group(row.group);
            bool isMaterial = row.group == "entity" && (row.key == "specular" || row.key == "shininess");
            const auto& value = item(data, row.key);
            bool available = ready && (value.is_array() || value.is_number() || (isMaterial && !data.empty()));
            if (row.row->IsVisible() != available)
                row.row->SetVisible(available);
            if (row.row->IsInactive() == available)
                row.row->SetInactive(!available);
            auto id = target(row.group);
            if (row.target != id)
            {
                for (auto* field : row.fields)
                {
                    if (field->IsFocused())
                        field->Defocus();
                    field->onChange.Disarm();
                    field->onSubmit.Disarm();
                }
                row.target = id;
                row.dirty = false;
                row.pending = {};
            }
            if (!available || row.pending.seq || row.pending.waitSnapshot)
                continue;

            if (row.dirty || std::ranges::any_of(row.fields, [](const auto* field) {
                    return field->IsFocused() || field->onChange.IsArmed();
                }))
                continue;

            for (size_t i = 0; i < row.fields.size(); ++i)
            {
                auto* field = row.fields[i];
                float next = value.is_array() ? value.at(i).get<float>() :
                             value.is_number() ? value.get<float>() : row.key == "shininess" ? 32 : 0;
                if (!std::isfinite(next))
                    continue;
                if (field->GetText() != field->numberFormat.Format(field->ClampValue(next)))
                {
                    field->SetValue(next);
                    field->onChange.Disarm();
                }
            }
        }

        for (auto& toggle : toggles)
        {
            if (toggle.panel != active)
                continue;
            const auto& value = item(group(toggle.group), toggle.key);
            bool available = ready && value.is_boolean();
            if (toggle.widget->IsVisible() != available)
                toggle.widget->SetVisible(available);
            if (toggle.widget->IsInactive() == available)
                toggle.widget->SetInactive(!available);
            if (available && !toggle.pending.seq && !toggle.pending.waitSnapshot &&
                toggle.widget->IsPressed() != value.get<bool>())
            {
                toggle.widget->SetPressed(value.get<bool>());
                toggle.widget->onChange.Disarm();
            }
        }

        if (active == RendererPanel)
        {
            shading->SetInactive(!ready);
            int mode = group("renderer").value("shading", 1);
            if (ready && !shadingPending.seq && !shadingPending.waitSnapshot && !shading->IsFocused() &&
                mode >= 0 && mode < static_cast<int>(shadingNames.size()) &&
                shading->GetCurrentLabel() != shadingNames[static_cast<size_t>(mode)])
            {
                shading->SetCurrent(shadingNames[static_cast<size_t>(mode)]);
                shading->onChange.Disarm();
            }
        }
    }
};
} // namespace

int main(int argc, char** argv)
{
    std::string socket = "/tmp/ronin-inspector-" + std::to_string(getuid()) + "/demo.sock";
    if (argc == 3 && std::string_view(argv[1]) == "--socket")
        socket = argv[2];
    else if (argc != 1)
    {
        std::fprintf(stderr, "Usage: ronin-inspector [--socket PATH]\n");
        return 2;
    }

    SetConfigFlags(FLAG_WINDOW_RESIZABLE);
    InitWindow(800, 570, "Ronin Inspector");
    if (!IsWindowReady())
        return 1;
    SetWindowMinSize(750, 520);
    SetTargetFPS(60);
    {
        Inspector inspector(std::move(socket));
        while (!WindowShouldClose())
            inspector.frame();
    }
    CloseWindow();
}
