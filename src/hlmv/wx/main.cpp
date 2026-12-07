// Static wx packages can define _UNICODE on the command line; the SDK uses narrow tchar.
#pragma push_macro("_UNICODE")
#undef _UNICODE
#include "model_session.h"
#include "flex_panel.h"
#include "jiggle_panel.h"
#include "material_panel.h"
#include "model_panel.h"
#include "qc_panel.h"
#include "render_panel.h"
#include "sequence_panel.h"
#include "studio_anim.h"
#pragma pop_macro("_UNICODE")

// Parse the SDK's tchar declarations before wxWidgets selects Unicode.
#undef _T
#undef __TFILE__

#include <wx/app.h>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/cmdline.h>
#include <wx/clipbrd.h>
#include <wx/colordlg.h>
#include <wx/config.h>
#include <wx/dataobj.h>
#include <wx/dcclient.h>
#include <wx/dirdlg.h>
#include <wx/dnd.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/frame.h>
#include <wx/geometry.h>
#include <wx/glcanvas.h>
#include <wx/gbsizer.h>
#include <wx/listbox.h>
#include <wx/log.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/notebook.h>
#include <wx/panel.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/slider.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>
#include <wx/statline.h>
#include <wx/textctrl.h>
#include <wx/timer.h>
#include <wx/utils.h>

#if defined(__WXGTK3__)
#pragma push_macro("schema")
#undef schema
#include <gtk/gtk.h>
#pragma pop_macro("schema")
#endif

#if defined(__WXMSW__)
#include <wx/msw/wrapwin.h>
#elif defined(__WXOSX__)
#include <dlfcn.h>
#elif wxUSE_GLCANVAS_EGL
#include <EGL/egl.h>
#else
#include <GL/glx.h>
#endif

#include <chrono>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace {
constexpr auto Title = "HLMV — wxWidgets";

struct ModelControls {
    ModelPanelData model;
    FlexPanelData flex;
    EyePanelData eyes;
    std::vector<std::string> bones;
    std::vector<std::string> sequences;
    std::vector<std::string> textures, materialPaths;
    std::vector<MaterialBuildReport> materialReports;
};

class ModelDropTarget final : public wxFileDropTarget {
public:
    explicit ModelDropTarget(std::function<void(const wxString &)> open) : m_open(std::move(open)) {}

    bool OnDropFiles(wxCoord, wxCoord, const wxArrayString &files) override
    {
        if (files.size() != 1 || !wxFileName(files[0]).GetExt().IsSameAs("mdl", false))
            return false;
        m_open(files[0]);
        return true;
    }

private:
    std::function<void(const wxString &)> m_open;
};

ModelRenderer::GLProc ResolveGL(void *, const char *name)
{
#if defined(__WXMSW__)
    if (auto proc = GetProcAddress(GetModuleHandleW(L"opengl32.dll"), name))
        return reinterpret_cast<ModelRenderer::GLProc>(proc);
    const auto proc = wglGetProcAddress(name);
    const auto address = reinterpret_cast<std::uintptr_t>(proc);
    return address > 3 && address != UINTPTR_MAX ? reinterpret_cast<ModelRenderer::GLProc>(proc) : nullptr;
#elif defined(__WXOSX__)
    return reinterpret_cast<ModelRenderer::GLProc>(dlsym(RTLD_DEFAULT, name));
#elif wxUSE_GLCANVAS_EGL
    return eglGetProcAddress(name);
#else
    return glXGetProcAddressARB(reinterpret_cast<const GLubyte *>(name));
#endif
}

wxGLAttributes CanvasAttributes()
{
    wxGLAttributes attributes;
    attributes.PlatformDefaults().RGBA().DoubleBuffer().Depth(24).EndList();
    return attributes;
}

class Viewport final : public wxGLCanvas {
public:
    explicit Viewport(wxFrame *parent) : wxGLCanvas(parent, CanvasAttributes())
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &Viewport::Paint, this);
        Bind(wxEVT_SIZE, [this](wxSizeEvent &event) { Refresh(false); event.Skip(); });
        for (auto event : {wxEVT_LEFT_DOWN, wxEVT_MIDDLE_DOWN, wxEVT_RIGHT_DOWN,
                           wxEVT_LEFT_DCLICK, wxEVT_MIDDLE_DCLICK, wxEVT_RIGHT_DCLICK})
            Bind(event, &Viewport::StartDrag, this);
        for (auto event : {wxEVT_LEFT_UP, wxEVT_MIDDLE_UP, wxEVT_RIGHT_UP})
            Bind(event, [this](wxMouseEvent &e) {
                if (e.LeftIsDown() || e.MiddleIsDown() || e.RightIsDown()) {
                    if (e.GetButton() == wxMOUSE_BTN_LEFT && m_scene) {
                        m_scene->renderer->endRotation();
                        Refresh(false);
                    }
                } else
                    EndDrag();
            });
        Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent &) { EndDrag(); });
        Bind(wxEVT_MOTION, &Viewport::Move, this);
        Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent &event) {
            if (m_scene && event.GetWheelAxis() == wxMOUSE_WHEEL_VERTICAL && event.GetWheelDelta() > 0 &&
                m_scene->renderer->wheel(120.f * event.GetWheelRotation() / event.GetWheelDelta()))
                Refresh(false);
        });
    }

    ~Viewport() override { EndDrag(); ReleaseModel(); }

    ModelControls Load(const std::string &path, const std::string &shaders)
    {
        auto scene = std::make_unique<Scene>();
        if (m_scene) {
            CopyRenderPanelSettings(m_scene->settings, scene->settings);
            scene->settings.speedScale = m_scene->settings.speedScale;
        }
        auto mesh = LoadViewerModel(path, scene->settings);
        ModelControls controls{ModelPanelData(mesh), FlexPanelData(mesh), EyePanelData(mesh), mesh.info.bones,
                               scene->settings.animation ? std::vector<std::string>{} : mesh.info.sequences,
                               mesh.textures, mesh.materialPaths, {}};
        if (!MakeCurrent())
            throw std::runtime_error("A desktop OpenGL context is required");
        std::string error;
        scene->settings.reportError = [&](std::string_view message) { error = message; };
        scene->settings.reportMaterial = [&](int index, std::string_view error, const std::vector<std::string> &ignored) {
            controls.materialReports.push_back({index, std::string(error), ignored});
        };
        scene->renderer = std::make_unique<ModelRenderer>(
            ModelRenderer::Options{.modelPath = path, .shaderDirectory = shaders}, std::move(mesh), &scene->settings);
        if (m_scene)
            scene->renderer->inheritOrbitCamera(*m_scene->renderer);
        scene->renderer->initialize(ResolveGL, nullptr);
        scene->settings.reportError = {};
        scene->settings.reportMaterial = {};
        if (!error.empty())
            throw std::runtime_error(error);
        m_scene = std::move(scene);
        m_framebufferSize = wxDefaultSize;
        Refresh(false);
        return controls;
    }

    ViewportSettings *Settings() { return m_scene ? &m_scene->settings : nullptr; }

    void Tick(float seconds)
    {
        if (!m_scene)
            return;
        auto &settings = m_scene->settings;
        if (settings.animation)
            settings.animation->Advance(seconds, settings.speedScale);
        if ((settings.speedScale > 0 && settings.animation) || m_scene->renderer->animating())
            Refresh(false);
    }

    void ReleaseModel()
    {
        if (m_scene) {
            m_context->SetCurrent(*this);
            m_scene.reset();
        }
    }

private:
    struct Scene {
        ViewportSettings settings;
        std::unique_ptr<ModelRenderer> renderer;
    };

    bool MakeCurrent()
    {
        if (!m_context)
            m_context = std::make_unique<wxGLContext>(this); // Legacy desktop context, not a core profile.
        return m_context->IsOK() && SetCurrent(*m_context);
    }

    void Paint(wxPaintEvent &)
    {
        wxPaintDC dc(this);
        if (!MakeCurrent())
            return;
        if (m_scene) {
            const auto size = GetClientSize() * GetContentScaleFactor();
            if (size != m_framebufferSize) {
                // wxGLCanvas does not reset the OpenGL viewport when its drawable resizes.
                glViewport(0, 0, size.x, size.y);
                m_scene->renderer->resize(size.x, size.y);
                m_framebufferSize = size;
            }
            m_scene->renderer->render();
        } else {
            glClearColor(0.25f, 0.25f, 0.25f, 1);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        SwapBuffers();
    }

    static wxPoint2DDouble PointerPosition(const wxMouseEvent &event)
    {
#if defined(__WXGTK3__)
        if (auto *native = gtk_get_current_event()) {
            wxPoint2DDouble position;
            const bool found = gdk_event_get_root_coords(native, &position.m_x, &position.m_y);
            gdk_event_free(native);
            if (found)
                return position;
        }
#endif
        return {double(event.GetX()), double(event.GetY())};
    }

    void StartDrag(wxMouseEvent &event)
    {
        if (!m_scene || HasCapture())
            return;
        m_mouse = PointerPosition(event);
        CaptureMouse();
        const auto size = GetClientSize();
        if (event.GetButton() == wxMOUSE_BTN_LEFT && !event.ControlDown() &&
            m_scene->renderer->beginRotation(float(event.GetX()) / size.x, float(event.GetY()) / size.y)) {
            Refresh(false);
            return;
        }
#if defined(__WXMSW__)
        const RAWINPUTDEVICE mouse{1, 2, 0, GetHandle()}; // Generic desktop / mouse, foreground only.
        m_rawMouse = RegisterRawInputDevices(&mouse, 1, sizeof(mouse));
        m_relativeMouse = true;
#endif
    }

    void EndDrag()
    {
        if (m_scene) {
            m_scene->renderer->endRotation();
            Refresh(false);
        }
#if defined(__WXMSW__)
        if (m_rawMouse) {
            const RAWINPUTDEVICE mouse{1, 2, RIDEV_REMOVE, nullptr};
            RegisterRawInputDevices(&mouse, 1, sizeof(mouse));
            m_rawMouse = false;
        }
#endif
        if (HasCapture())
            ReleaseMouse();
    }

    void Drag(bool left, bool control, float dx, float dy)
    {
        using Mode = ModelRenderer::Drag;
        if (m_scene->renderer->drag(left ? (control ? Mode::Light : Mode::Orbit) : Mode::Pan, dx, dy))
            Refresh(false);
    }

#if defined(__WXMSW__)
    WXLRESULT MSWWindowProc(WXUINT message, WXWPARAM wParam, WXLPARAM lParam) override
    {
        if (message == WM_INPUT && m_rawMouse && HasCapture() && m_scene) {
            RAWINPUT input;
            UINT size = sizeof(input);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, &input, &size,
                                sizeof(RAWINPUTHEADER)) != UINT(-1) && input.header.dwType == RIM_TYPEMOUSE) {
                const auto &mouse = input.data.mouse;
                m_relativeMouse = !(mouse.usFlags & MOUSE_MOVE_ABSOLUTE);
                const bool left = GetKeyState(VK_LBUTTON) < 0;
                if (m_relativeMouse && (left || GetKeyState(VK_MBUTTON) < 0 || GetKeyState(VK_RBUTTON) < 0))
                    Drag(left, GetKeyState(VK_CONTROL) < 0, float(mouse.lLastX), float(mouse.lLastY));
            }
        }
        return wxGLCanvas::MSWWindowProc(message, wParam, lParam);
    }

    bool m_rawMouse = false;
    bool m_relativeMouse = true;
#endif

    void Move(wxMouseEvent &event)
    {
        if (!m_scene || !HasCapture() || !event.Dragging())
            return;
        const auto position = PointerPosition(event);
        const auto delta = position - m_mouse;
        m_mouse = position;
        const auto size = GetClientSize();
        if (event.LeftIsDown() && m_scene->renderer->dragRotation(float(delta.m_x) / size.x, float(delta.m_y) / size.y)) {
            Refresh(false);
            return;
        }
#if defined(__WXMSW__)
        if (m_rawMouse && m_relativeMouse)
            return; // Relative devices already delivered this motion through WM_INPUT.
#endif
        Drag(event.LeftIsDown(), event.ControlDown(), float(delta.m_x), float(delta.m_y));
    }

    std::unique_ptr<wxGLContext> m_context;
    std::unique_ptr<Scene> m_scene;
    wxPoint2DDouble m_mouse;
    wxSize m_framebufferSize = wxDefaultSize;
};

class WxFlexPanel final : public wxPanel, private ControlGrid {
public:
    WxFlexPanel(wxWindow *parent, std::function<void()> redraw) : wxPanel(parent)
    {
        auto *layout = new wxBoxSizer(wxVERTICAL);
        auto *gridLayout = new wxBoxSizer(wxVERTICAL);
        gridLayout->Add(m_grid, 0, wxEXPAND | wxALL, 6);
        m_scroll->SetSizer(gridLayout);
        m_scroll->SetScrollRate(10, 10);
        layout->Add(m_scroll, 1, wxEXPAND);
        layout->Add(m_toolbar, 0, wxLEFT | wxRIGHT | wxBOTTOM, 6);
        SetSizer(layout);
        layout->SetMinSize(wxSize(0, 0));
        m_panel.emplace(static_cast<ControlGrid &>(*this), std::move(redraw));
    }

    void Load(FlexPanelData data, ViewportSettings *settings)
    {
        m_panel->Load(std::move(data), settings);
    }

private:
    static constexpr int Ticks = 100;

    void AddSlider(int row, int column, std::function<void(float)> changed) override
    {
        auto *label = new wxStaticText(m_scroll, wxID_ANY, "");
        auto *slider = new wxSlider(m_scroll, wxID_ANY, 0, 0, Ticks, wxDefaultPosition, wxSize(84, -1));
        slider->Bind(wxEVT_SLIDER, [changed = std::move(changed)](wxCommandEvent &event) {
            changed(float(event.GetInt()) / Ticks);
        });
        m_grid->Add(label, wxGBPosition(row, 3 * column), wxDefaultSpan, wxALIGN_CENTER_VERTICAL);
        m_grid->Add(slider, wxGBPosition(row, 3 * column + 1), wxDefaultSpan, wxEXPAND);
        if (row == 0)
            m_grid->AddGrowableCol(3 * column + 1);
        m_sliders.emplace_back(label, slider);
    }

    void AddColumnSeparator(int afterColumn, int rows) override
    {
        auto *separator = new wxStaticLine(m_scroll, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLI_VERTICAL);
        m_grid->Add(separator, wxGBPosition(0, 3 * afterColumn + 2), wxGBSpan(rows, 1), wxEXPAND);
    }

    void SetSlider(int index, std::string_view name, float value, bool enabled) override
    {
        const auto [label, slider] = m_sliders[index];
        const auto text = name.empty() ? wxString{} : wxString::FromUTF8(name.data(), name.size());
        label->SetLabelText(text);
        label->SetToolTip(text);
        slider->SetName(text);
        slider->SetToolTip("Flex Scale");
        slider->SetValue(wxRound(value * Ticks));
        slider->Enable(enabled);
    }

    void AddButton(const char *text, std::function<void()> clicked) override
    {
        auto *button = new wxButton(this, wxID_ANY, wxString::FromUTF8(text));
        button->Bind(wxEVT_BUTTON, [clicked = std::move(clicked)](wxCommandEvent &) { clicked(); });
        m_toolbar->Add(button, 0, wxRIGHT, 4);
        m_buttons.push_back(button);
    }

    void SetButtonEnabled(int index, bool enabled) override { m_buttons[index]->Enable(enabled); }
    void AddToolbarLabel() override
    {
        m_page = new wxStaticText(this, wxID_ANY, "");
        m_toolbar->Add(m_page, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4);
    }
    void SetToolbarLabel(std::string_view text) override
    {
        m_page->SetLabel(wxString::FromUTF8(text.data(), text.size()));
        Layout();
        m_scroll->FitInside();
    }

    wxScrolledWindow *m_scroll = new wxScrolledWindow(this);
    wxGridBagSizer *m_grid = new wxGridBagSizer(3, 4);
    wxBoxSizer *m_toolbar = new wxBoxSizer(wxHORIZONTAL);
    wxStaticText *m_page = nullptr;
    std::vector<std::pair<wxStaticText *, wxSlider *>> m_sliders;
    std::vector<wxButton *> m_buttons;
    std::optional<FlexPanel> m_panel;
};

class WxRenderPanel final : public wxPanel, private RenderPanelView {
public:
    WxRenderPanel(wxWindow *parent, Viewport &viewport, std::function<void(bool)> modeChanged)
        : wxPanel(parent), m_modeChanged(std::move(modeChanged))
    {
        SetSizer(m_layout);
        BuildRenderPanel(*this, {}, [&viewport] { return viewport.Settings(); },
                         [&viewport] { viewport.Refresh(false); });
        Disable();
    }

    void SetWireframe(bool wireframe)
    {
        m_mode->SetSelection(wireframe ? 0 : 1);
        m_wireframeChanged(wireframe);
        m_modeChanged(wireframe);
    }

private:
    void AddWireframeMode(bool wireframe, std::function<void(bool)> changed) override
    {
        auto *row = Field("Render mode:");
        m_mode = new wxChoice(this, wxID_ANY);
        m_mode->Append("Wireframe");
        m_mode->Append("Textured");
        m_mode->SetSelection(wireframe ? 0 : 1);
        m_wireframeChanged = std::move(changed);
        row->Add(m_mode);
        m_mode->Bind(wxEVT_CHOICE, [this](wxCommandEvent &event) { SetWireframe(event.GetSelection() == 0); });
    }

    void AddToggle(RenderToggle, const char *text, bool checked, std::function<void(bool)> changed) override
    {
        auto *box = new wxCheckBox(this, wxID_ANY, wxString::FromUTF8(text));
        box->SetValue(checked);
        box->Bind(wxEVT_CHECKBOX, [changed = std::move(changed)](wxCommandEvent &e) { changed(e.IsChecked()); });
        m_layout->Add(box, 0, wxLEFT | wxTOP, 6);
    }

    void AddFov(float value, std::function<void(float)> changed) override
    {
        auto *row = Field("FOV:");
        auto *field = new wxTextCtrl(this, wxID_ANY, wxString::Format("%g", double(value)), wxDefaultPosition,
                                     wxSize(64, -1));
        row->Add(field);
        field->Bind(wxEVT_TEXT, [field, changed = std::move(changed)](wxCommandEvent &) {
            double fov;
            if (field->GetValue().ToDouble(&fov))
                changed(float(fov));
        });
    }

    void AddAxisLength(float value, int min, int max, std::function<void(float)> changed) override
    {
        auto *row = Field("Axis Len:");
        auto *slider = new wxSlider(this, wxID_ANY, wxRound(value), min, max);
        row->Add(slider, 1, wxALIGN_CENTER_VERTICAL);
        slider->Bind(wxEVT_SLIDER, [changed = std::move(changed)](wxCommandEvent &e) { changed(float(e.GetInt())); });
    }

    wxBoxSizer *Field(const char *label)
    {
        auto *row = new wxBoxSizer(wxHORIZONTAL);
        row->Add(new wxStaticText(this, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4);
        m_layout->Add(row, 0, wxEXPAND | wxALL, 6);
        return row;
    }

    wxFlexGridSizer *m_layout = new wxFlexGridSizer(3, 4, 16);
    wxChoice *m_mode;
    std::function<void(bool)> m_wireframeChanged, m_modeChanged;
};

class WxModelFields final : public wxPanel, private ModelPanelView {
public:
    WxModelFields(wxWindow *parent, Viewport &viewport) : wxPanel(parent)
    {
        auto *layout = new wxBoxSizer(wxVERTICAL);
        layout->Add(m_row, 0, wxEXPAND | wxBOTTOM, 4);
        m_bodyInfo = new wxStaticText(this, wxID_ANY, "");
        layout->Add(m_bodyInfo, 0, wxEXPAND);
        SetSizer(layout);
        m_panel.emplace(static_cast<ModelPanelView &>(*this), [&viewport] { viewport.Refresh(false); });
    }

    void Load(ModelPanelData data, ViewportSettings *settings) { m_panel->Load(std::move(data), settings); }
    const wxString &Summary() const { return m_summary; }

private:
    void AddChoice(ModelChoice id, const char *text, std::function<void(int)> changed) override
    {
        m_row->Add(new wxStaticText(this, wxID_ANY, wxString::FromUTF8(text)), 0,
                   wxALIGN_CENTER_VERTICAL | wxRIGHT, 4);
        auto *choice = new wxChoice(this, wxID_ANY, wxDefaultPosition, wxSize(100, -1));
        m_choices[std::to_underlying(id)] = choice;
        m_row->Add(choice, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
        choice->Bind(wxEVT_CHOICE, [changed = std::move(changed)](wxCommandEvent &e) { changed(e.GetSelection()); });
    }

    void SetChoice(ModelChoice id, std::span<const std::string> names, int selected) override
    {
        auto *choice = m_choices[std::to_underlying(id)];
        choice->Clear();
        for (const auto &name : names)
            choice->Append(wxString::FromUTF8(name));
        choice->SetSelection(selected);
        choice->Enable(!names.empty());
    }

    void AddRoll(const char *text, std::function<void()> clicked) override
    {
        m_roll = new wxButton(this, wxID_ANY, wxString::FromUTF8(text));
        m_row->Add(m_roll, 0, wxALIGN_CENTER_VERTICAL);
        m_roll->Bind(wxEVT_BUTTON, [clicked = std::move(clicked)](wxCommandEvent &) { clicked(); });
    }

    void SetRollEnabled(bool enabled) override { m_roll->Enable(enabled); }
    void SetSummary(std::string_view text) override { m_summary = wxString::FromUTF8(text.data(), text.size()); }
    void SetBodyInfo(std::string_view text) override
    {
        wxString label = text.empty() ? wxString{} : wxString::FromUTF8(text.data(), text.size());
        label.Replace("\n", "   ");
        m_bodyInfo->SetLabel(label);
    }

    wxBoxSizer *m_row = new wxBoxSizer(wxHORIZONTAL);
    wxChoice *m_choices[3]{};
    wxButton *m_roll = nullptr;
    wxStaticText *m_bodyInfo;
    wxString m_summary;
    std::optional<ModelPanel> m_panel;
};

class WxQcForm final : public wxScrolledWindow, public QcFormView {
public:
    explicit WxQcForm(wxWindow *parent) : wxScrolledWindow(parent)
    {
        auto *layout = new wxBoxSizer(wxVERTICAL);
        layout->Add(m_grid, 0, wxEXPAND | wxALL, 6);
        SetSizer(layout);
        SetScrollRate(10, 10);
    }

    TextField AddText(QcCell cell, const char *label, const char *initial, Text changed) override
    {
        auto *row = Row(cell, label);
        auto *field = new wxTextCtrl(row, wxID_ANY, Utf8(initial), wxDefaultPosition,
                                     wxSize(65, -1), changed ? 0 : wxTE_READONLY);
        row->GetSizer()->Add(field, 1, wxALIGN_CENTER_VERTICAL);
        if (changed)
            field->Bind(wxEVT_TEXT, [changed = std::move(changed)](wxCommandEvent &event) {
                changed(event.GetString().utf8_string());
            });
        return {[field](std::string_view text) {
                    const auto value = Utf8(text);
                    if (field->GetValue() != value)
                        field->ChangeValue(value);
                }, Visibility(row)};
    }

    ChoiceField AddChoice(QcCell cell, const char *label, std::function<void(int)> changed) override
    {
        auto *row = Row(cell, label);
        auto *choice = new wxChoice(row, wxID_ANY, wxDefaultPosition, wxSize(110, -1));
        row->GetSizer()->Add(choice, 1, wxALIGN_CENTER_VERTICAL);
        choice->Bind(wxEVT_CHOICE, [changed = std::move(changed)](wxCommandEvent &event) {
            changed(event.GetSelection());
        });
        return {[choice](const std::vector<std::string> &names) {
                    choice->Clear();
                    for (const auto &name : names)
                        choice->Append(Utf8(name));
                    if (!names.empty())
                        choice->SetSelection(0);
                }, Visibility(row), [choice](int selected) { choice->SetSelection(selected); }};
    }

    CheckField AddCheck(QcCell cell, const char *label, std::function<void(bool)> changed, uint32_t rgb = 0) override
    {
        auto *box = new wxCheckBox(this, wxID_ANY, Utf8(label));
        Tint(box, rgb);
        box->Bind(wxEVT_CHECKBOX, [changed = std::move(changed)](wxCommandEvent &event) { changed(event.IsChecked()); });
        Place(cell, box);
        return {[box](bool checked) { box->SetValue(checked); }, Visibility(box),
                [box](bool enabled) { box->Enable(enabled); }};
    }

    ButtonField AddButton(QcCell cell, const char *label, std::function<void()> clicked) override
    {
        auto *button = new wxButton(this, wxID_ANY, Utf8(label));
        button->Bind(wxEVT_BUTTON, [clicked = std::move(clicked)](wxCommandEvent &) { clicked(); });
        Place(cell, button);
        return {[button](std::string_view text) {
                    const auto value = Utf8(text);
                    if (button->GetLabel() != value)
                        button->SetLabel(value);
                }, [button](bool enabled) { button->Enable(enabled); }};
    }

    SliderField AddSlider(QcCell cell, const char *label, int steps, std::function<void(float)> changed) override
    {
        auto *row = Row(cell, label);
        auto *slider = new wxSlider(row, wxID_ANY, 0, 0, steps, wxDefaultPosition, wxSize(92, -1));
        row->GetSizer()->Add(slider, 1, wxALIGN_CENTER_VERTICAL);
        slider->Bind(wxEVT_SLIDER, [steps, changed = std::move(changed)](wxCommandEvent &event) {
            changed(float(event.GetInt()) / steps);
        });
        return {[slider, steps](float value) { slider->SetValue(wxRound(value * steps)); }, Visibility(row)};
    }

    Text AddLabel(QcCell cell, uint32_t rgb = 0) override
    {
        auto *label = new wxStaticText(this, wxID_ANY, "");
        Tint(label, rgb);
        Place(cell, label);
        return [this, label](std::string_view text) {
            const auto value = Utf8(text);
            if (label->GetLabelText() != value) {
                label->SetLabelText(value);
                Layout();
                FitInside();
            }
        };
    }

    ListField AddList(QcCell cell, std::function<void(int)> changed) override
    {
        auto *list = new wxListBox(this, wxID_ANY, wxDefaultPosition, wxSize(130, 100), 0, nullptr, wxLB_HSCROLL);
        Place(cell, list);
        list->Bind(wxEVT_LISTBOX, [changed = std::move(changed)](wxCommandEvent &event) {
            changed(event.GetSelection());
        });
        return {[list](const std::vector<std::string> &names) {
                    while (list->GetCount() > names.size())
                        list->Delete(list->GetCount() - 1);
                    for (unsigned i = 0; i < names.size(); ++i) {
                        const auto text = Utf8(names[i]);
                        if (i == list->GetCount())
                            list->Append(text);
                        else if (list->GetString(i) != text)
                            list->SetString(i, text);
                    }
                }, [list](int row) {
                    if (list->GetSelection() != row)
                        list->SetSelection(row);
                }, [list](int row, std::string_view name) {
                    const auto text = Utf8(name);
                    if (list->GetString(row) != text) {
                        const int selected = list->GetSelection();
                        list->SetString(row, text);
                        if (list->GetSelection() != selected)
                            list->SetSelection(selected);
                    }
                }};
    }

    NumberField AddNumber(QcCell cell, std::function<void(float)> changed, const char *label,
                          float min, float max, uint32_t rgb = 0) override
    {
        return MakeNumber(Row(cell, label, rgb), std::move(changed), min, max);
    }

    VectorField AddVector(QcCell cell, const char *label, QcVectorSize size, VectorChanged changed) override
    {
        auto *row = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_SIMPLE);
        auto *layout = new wxBoxSizer(wxHORIZONTAL);
        row->SetSizer(layout);
        layout->Add(new wxStaticText(row, wxID_ANY, Utf8(label)), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 5);
        VectorField field{size, {}, Visibility(row)};
        for (int i = 0; i < int(size); ++i) {
            auto *part = MakeRow(row, QcAxisLabels[i], QcAxisColors[i]);
            field.components[i] = MakeNumber(part, [changed, i](float value) { changed(i, value); }, -100000, 100000,
                                              wxDefaultSize);
            layout->Add(part, 0, wxALIGN_CENTER_VERTICAL | wxALL, 2);
        }
        m_grid->Add(row, wxGBPosition(cell.row, cell.column), wxGBSpan(cell.height, cell.span));
        return field;
    }

    NumberField MakeNumber(wxPanel *row, std::function<void(float)> changed, float min, float max,
                           wxSize size = wxSize(93, -1))
    {
        auto *spin = new wxSpinCtrlDouble(row, wxID_ANY, {}, wxDefaultPosition, size,
                                          wxSP_ARROW_KEYS, min, max, 0, .05);
        spin->SetDigits(3);
        row->GetSizer()->Add(spin, 1, wxALIGN_CENTER_VERTICAL);
        spin->Bind(wxEVT_SPINCTRLDOUBLE, [changed = std::move(changed)](wxSpinDoubleEvent &event) {
            changed(float(event.GetValue()));
        });
        return {[spin](float value, float step) {
                    spin->SetIncrement(step);
                    // GTK reparses the displayed text on focus loss. Seed the same three-digit value.
                    spin->SetValue(std::round(double(value) * 1000.0) / 1000.0);
                }, Visibility(row), [row](bool enabled) { row->Enable(enabled); }};
    }

    QcFormView &AddPage(QcCell cell, const char *title) override
    {
        if (!m_book) {
            m_book = new wxNotebook(this, wxID_ANY);
            m_book->SetMinSize(wxSize(640, 320));
            Place(cell, m_book);
            m_grid->AddGrowableCol(0, 1);
            m_grid->AddGrowableCol(cell.column, 4);
        }
        auto *page = new WxQcForm(m_book);
        m_book->AddPage(page, Utf8(title));
        return *page;
    }

    void ExpandColumns()
    {
        for (const int col : {0, 2, 4, 5, 6})
            m_grid->AddGrowableCol(col);
        Layout();
        FitInside();
    }

    std::optional<IkRulePanel> ik;
    std::optional<SequencePanel> sequence;
    std::optional<MaterialPanel> materials;
    std::optional<JigglePanel> jiggle;
    std::optional<EyesPanel> eyes;

private:
    static wxString Utf8(std::string_view text)
    {
        return text.empty() ? wxString{} : wxString::FromUTF8(text.data(), text.size());
    }

    void Place(QcCell cell, wxWindow *widget)
    {
        m_grid->Add(widget, wxGBPosition(cell.row, cell.column), wxGBSpan(cell.height, cell.span), wxEXPAND);
    }

    static void Tint(wxWindow *widget, uint32_t rgb)
    {
        if (rgb)
            widget->SetForegroundColour(wxColour((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255));
    }

    wxPanel *Row(QcCell cell, const char *label, uint32_t rgb = 0)
    {
        auto *row = MakeRow(this, label, rgb);
        Place(cell, row);
        return row;
    }

    static wxPanel *MakeRow(wxWindow *parent, const char *label, uint32_t rgb)
    {
        auto *row = new wxPanel(parent);
        auto *sizer = new wxBoxSizer(wxHORIZONTAL);
        if (*label) {
            auto *text = new wxStaticText(row, wxID_ANY, Utf8(label));
            Tint(text, rgb);
            sizer->Add(text, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4);
        }
        row->SetSizer(sizer);
        return row;
    }

    std::function<void(bool)> Visibility(wxWindow *row)
    {
        return [this, row](bool shown) {
            if (row->Show(shown)) {
                Layout();
                FitInside();
            }
        };
    }

    wxGridBagSizer *m_grid = new wxGridBagSizer(4, 6);
    wxNotebook *m_book = nullptr;
};

class Viewer final : public wxFrame {
public:
    explicit Viewer(std::string shaders)
        : wxFrame(nullptr, wxID_ANY, wxString::FromUTF8(Title), wxDefaultPosition, wxSize(900, 650)),
          m_shaders(std::move(shaders)), m_clock(this)
    {
        if (m_shaders.empty())
            m_shaders = FindSfmShaderDirectory(m_config.Read("sfmFolder").utf8_string());
        auto *file = new wxMenu;
        file->Append(wxID_OPEN, "&Open Model...\tCtrl+O");
        const int reload = file->Append(wxID_ANY, "&Refresh\tF5")->GetId();
        file->Enable(reload, false);
        file->Append(wxID_EXIT);
        auto *view = new wxMenu;
        const int wireframe = view->AppendCheckItem(wxID_ANY, "&Wireframe Mode\tCtrl+W")->GetId();
        view->Enable(wireframe, false);
        m_modelItems.push_back(wireframe);
        Bind(wxEVT_MENU, [this](wxCommandEvent &event) { m_renderPanel->SetWireframe(event.IsChecked()); }, wireframe);
        const int center = view->Append(wxID_ANY, "&Center View")->GetId();
        const int info = view->Append(wxID_ANY, "Model &Info...")->GetId();
        view->Enable(center, false);
        view->Enable(info, false);
        view->AppendSeparator();
        constexpr struct { const char *label; SequenceOption option; } sequenceOptions[] = {
            {"Show Activities", SequenceOption::Activities},
            {"Show hidden", SequenceOption::Hidden},
            {"Show sequence numbers", SequenceOption::Indices},
            {"Sort sequences", SequenceOption::Sort},
        };
        for (const auto &[label, option] : sequenceOptions) {
            const int id = view->AppendCheckItem(wxID_ANY, label)->GetId();
            Bind(wxEVT_MENU, [this, option](wxCommandEvent &event) {
                m_sequencePanel->sequence->SetOption(option, event.IsChecked());
            }, id);
        }
        auto *menu = new wxMenuBar;
        menu->Append(file, "&File");
        menu->Append(view, "&View");
        SetMenuBar(menu);
        CreateStatusBar();
        SetStatusText("Open a Source .mdl model (Ctrl+O).");

        auto *layout = new wxBoxSizer(wxVERTICAL);
        m_viewport = new Viewport(this);
        layout->Add(m_viewport, 1, wxEXPAND);
        m_viewport->SetDropTarget(new ModelDropTarget([this](const wxString &path) { CallAfter([this, path] { Open(path); }); }));
        auto *tabs = new wxNotebook(this, wxID_ANY);
        auto *frameRow = new wxBoxSizer(wxHORIZONTAL);
        frameRow->Add(new wxStaticText(this, wxID_ANY, "Frame"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4);
        m_frame = new wxSlider(this, wxID_ANY, 0, 0, 1);
        frameRow->Add(m_frame, 1, wxALIGN_CENTER_VERTICAL);
        m_renderPanel = new WxRenderPanel(tabs, *m_viewport, [this, wireframe](bool enabled) {
            GetMenuBar()->Check(wireframe, enabled);
        });
        tabs->AddPage(m_renderPanel, "Render");
        m_sequencePanel = new WxQcForm(tabs);
        m_sequencePanel->sequence.emplace(*m_sequencePanel, [this](int maxFrame, float current) {
            const int maximum = std::max(1, maxFrame);
            if (m_frame->GetMax() != maximum)
                m_frame->SetRange(0, maximum);
            const bool enabled = maxFrame > 0;
            if (m_frame->IsEnabled() != enabled)
                m_frame->Enable(enabled);
            const int value = int(current);
            if (m_frame->GetValue() != value)
                m_frame->SetValue(value);
        }, [this] { m_viewport->Refresh(false); });
        tabs->AddPage(m_sequencePanel, "Sequence");
        auto *model = new wxPanel(tabs);
        tabs->AddPage(model, "Model", true);
        m_flexPanel = new WxFlexPanel(tabs, [this] { m_viewport->Refresh(false); });
        tabs->AddPage(m_flexPanel, "Flex");
        m_eyesPanel = new WxQcForm(tabs);
        m_eyesPanel->eyes.emplace(*m_eyesPanel, [this] { m_viewport->Refresh(false); });
        tabs->AddPage(m_eyesPanel, "Eyes");
        m_bonesTab = new WxQcForm(tabs);
        m_boneChoice = m_bonesTab->AddChoice({0, 0}, "Bone", [this](int selected) {
            if (auto *settings = m_viewport->Settings()) {
                settings->gizmoBone = selected;
                m_viewport->Refresh(false);
            }
        });
        m_bonesTab->AddButton({1, 0}, "Reset bone rotation", [this] {
            if (auto *settings = m_viewport->Settings(); settings && settings->animation)
                settings->animation->previewBoneRotations.erase(settings->gizmoBone);
            m_viewport->Refresh(false);
        });
        m_bonesTab->AddLabel({2, 0})("Drag a colored ring to rotate about a local bone axis.");
        tabs->AddPage(m_bonesTab, "Bones");
        tabs->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [this, tabs](wxBookCtrlEvent &event) {
            if (event.GetEventObject() == tabs && tabs->GetCurrentPage() != m_eyesPanel)
                m_eyesPanel->eyes->EndRotation();
            if (auto *settings = m_viewport->Settings()) {
                settings->showBoneGizmo = tabs->GetCurrentPage() == m_bonesTab;
                m_viewport->Refresh(false);
            }
            event.Skip();
        });
        m_jigglePanel = new WxQcForm(tabs);
        m_jigglePanel->jiggle.emplace(*m_jigglePanel, [this] { m_viewport->Refresh(false); }, [this](std::string_view error) {
            wxMessageBox(wxString::FromUTF8(error.data(), error.size()), "Save MDL", wxOK | wxICON_ERROR, this);
        }, [this](std::string_view path) { return Open(wxString::FromUTF8(path.data(), path.size())); });
        tabs->AddPage(m_jigglePanel, "Jiggle Bones");
        const auto frame = [this] { return m_sequencePanel->sequence->CurrentFrame(); };
        m_ikRule = new WxQcForm(tabs);
        m_ikRule->ik.emplace(*m_ikRule, frame);
        tabs->AddPage(m_ikRule, "IKRule");
        auto *events = new WxQcForm(tabs);
        BuildEventPanel(*events, frame);
        tabs->AddPage(events, "Events");
        m_materialsPanel = new WxQcForm(tabs);
        m_materialsPanel->materials.emplace(*m_materialsPanel, MaterialPanel::Services{
            .redraw = [this] { m_viewport->Refresh(false); },
            .copy = [](std::string_view text) {
                if (!wxTheClipboard->Open())
                    throw std::runtime_error("Could not open the clipboard");
                const bool copied = wxTheClipboard->SetData(new wxTextDataObject(wxString::FromUTF8(text.data(), text.size())));
                wxTheClipboard->Close();
                if (!copied)
                    throw std::runtime_error("Could not copy VMT to the clipboard");
            },
            .error = [this](std::string_view text) {
                wxMessageBox(wxString::FromUTF8(text.data(), text.size()), "Sync materials", wxOK | wxICON_ERROR, this);
            },
            .pickColor = [this](RenderColor initial, const std::function<void(RenderColor)> &preview) {
                wxColourData data;
                data.SetColour(wxColour(initial.r, initial.g, initial.b));
                wxColourDialog picker(this, &data);
                auto current = initial;
                const auto update = [&](const wxColour &value) {
                    const RenderColor color{value.Red(), value.Green(), value.Blue()};
                    if (color != current) {
                        preview(color);
                        current = color;
                    }
                };
                // shortcut: GTK applies the color on OK; add a GTK change hook if wx exposes no live event.
                picker.Bind(wxEVT_COLOUR_CHANGED, [&](wxColourDialogEvent &event) { update(event.GetColour()); });
                if (picker.ShowModal() != wxID_OK)
                    return false;
                update(picker.GetColourData().GetColour());
                return true;
            },
        });
        m_materialsPanel->ExpandColumns();
        tabs->AddPage(m_materialsPanel, "Materials");
        tabs->SetMinSize(wxSize(-1, 180));
        auto *controls = new wxBoxSizer(wxVERTICAL);
        m_modelPanel = new WxModelFields(model, *m_viewport);
        controls->Add(m_modelPanel, 0, wxEXPAND | wxALL, 6);
        model->SetSizer(controls);
        layout->Add(tabs, 0, wxEXPAND);
        layout->Add(frameRow, 0, wxEXPAND | wxALL, 4);
        SetMinSize(wxSize(640, 400));
        SetSizer(layout);
        const auto fitTabs = [this, tabs] {
            const auto *page = tabs->GetCurrentPage();
            const int height = page == m_flexPanel ? std::clamp(GetClientSize().y / 2, 180, 380)
                             : page == m_jigglePanel ? std::clamp(GetClientSize().y / 2, 180, 395)
                             : page == m_eyesPanel ? std::clamp(GetClientSize().y / 2, 210, 420)
                             : page == m_materialsPanel ? 308 : 180;
            tabs->SetMinSize(wxSize(-1, height));
        };
        tabs->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [this, tabs, fitTabs](wxBookCtrlEvent &event) {
            if (event.GetEventObject() == tabs) {
                fitTabs();
                Layout();
            }
            event.Skip();
        });
        Bind(wxEVT_SIZE, [fitTabs](wxSizeEvent &event) {
            fitTabs();
            event.Skip();
        });
        Bind(wxEVT_MENU, [this](wxCommandEvent &) {
            wxFileDialog dialog(this, "Open Source model", {}, {}, "Source models (*.mdl)|*.mdl",
                                wxFD_OPEN | wxFD_FILE_MUST_EXIST);
            if (dialog.ShowModal() == wxID_OK)
                Open(dialog.GetPath());
        }, wxID_OPEN);
        Bind(wxEVT_MENU, [this](wxCommandEvent &) { Close(); }, wxID_EXIT);
        Bind(wxEVT_MENU, [this](wxCommandEvent &) { Open(m_path); }, reload);
        Bind(wxEVT_MENU, [this](wxCommandEvent &) {
            m_viewport->Settings()->centerView = true;
            m_viewport->Refresh(false);
        }, center);
        Bind(wxEVT_MENU, [this](wxCommandEvent &) {
            wxMessageBox(m_modelPanel->Summary(), "Model Info", wxOK, this);
        }, info);
        m_modelItems.insert(m_modelItems.end(), {reload, center, info});
        m_frame->Bind(wxEVT_SLIDER, [this](wxCommandEvent &event) {
            m_sequencePanel->sequence->Scrub(event.GetInt());
        });
        Bind(wxEVT_TIMER, [this](wxTimerEvent &) {
            const auto now = std::chrono::steady_clock::now();
            m_viewport->Tick(std::chrono::duration<float>(now - m_lastTick).count());
            m_lastTick = now;
            m_sequencePanel->sequence->Tick();
        });
        Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &event) {
            m_clock.Stop();
            m_viewport->ReleaseModel();
            event.Skip();
        });
    }

    bool Open(const wxString &path)
    {
        try {
            if (m_shaders.empty() && !ChooseShaders())
                return false;
            const auto modelPath = path.utf8_string();
            auto model = m_viewport->Load(modelPath, m_shaders);
            auto &materialPanel = *m_materialsPanel->materials;
            materialPanel.Load(modelPath, model.textures, model.materialPaths, *m_viewport->Settings(), model.materialReports);
            m_viewport->Settings()->reportMaterial =
                [&materialPanel](int index, std::string_view error, const std::vector<std::string> &ignored) {
                    materialPanel.ReportBuild(index, error, ignored);
                };
            m_boneChoice.set(model.bones);
            m_viewport->Settings()->gizmoBone = model.bones.empty() ? -1 : 0;
            m_viewport->Settings()->showBoneGizmo = m_bonesTab->IsShown();
            m_ikRule->ik->SetBones(model.bones);
            m_jigglePanel->jiggle->Load(modelPath, std::move(model.bones), m_viewport->Settings());
            m_modelPanel->Load(std::move(model.model), m_viewport->Settings());
            m_renderPanel->Enable();
            m_eyesPanel->eyes->Load(model.flex, std::move(model.eyes), modelPath, m_viewport->Settings());
            m_flexPanel->Load(std::move(model.flex), m_viewport->Settings());
            m_path = path;
            for (int id : m_modelItems)
                GetMenuBar()->Enable(id, true);
            m_sequencePanel->sequence->Load(m_viewport->Settings(), model.sequences);
            m_lastTick = std::chrono::steady_clock::now();
            m_clock.Start(16);
            SetTitle(wxString::FromUTF8(Title) + " - " + wxFileName(path).GetFullName());
            SetStatusText("Left drag: orbit | Right/middle drag: pan | Ctrl+left drag: light | Wheel: zoom");
            return true;
        } catch (const std::exception &error) {
            wxMessageBox(wxString::FromUTF8(error.what()), "Could not open model", wxOK | wxICON_ERROR, this);
            return false;
        }
    }

    static std::string ShaderDirectory(const wxString &path)
    {
        auto shaders = FindSfmShaderDirectory(path.utf8_string());
        if (shaders.empty())
            throw std::runtime_error("No Source Filmmaker shaders found in the selected directory");
        return shaders;
    }

private:
    bool ChooseShaders()
    {
        auto folder = m_config.Read("sfmFolder");
        while (true) {
            wxDirDialog dialog(this, "Select the Source Filmmaker installation or shader directory",
                               wxDirExists(folder) ? folder : wxString{}, wxDD_DIR_MUST_EXIST);
            if (dialog.ShowModal() != wxID_OK)
                return false;
            folder = dialog.GetPath();
            m_shaders = FindSfmShaderDirectory(folder.utf8_string());
            if (!m_shaders.empty()) {
                m_config.Write("sfmFolder", folder);
                m_config.Flush();
                return true;
            }
            wxMessageBox("Select the Source Filmmaker installation, its game folder, or its platform/shaders/fxc folder.",
                         "SFM shaders not found", wxOK | wxICON_WARNING, this);
        }
    }

    wxConfig m_config{"hlmv_wx", "studiomdl_v2"};
    Viewport *m_viewport;
    std::string m_shaders;
    wxTimer m_clock;
    std::chrono::steady_clock::time_point m_lastTick;
    wxString m_path;
    std::vector<int> m_modelItems;
    WxModelFields *m_modelPanel;
    WxQcForm *m_sequencePanel;
    wxSlider *m_frame;
    WxFlexPanel *m_flexPanel;
    WxQcForm *m_eyesPanel;
    WxQcForm *m_bonesTab;
    QcFormView::ChoiceField m_boneChoice;
    WxRenderPanel *m_renderPanel;
    WxQcForm *m_ikRule;
    WxQcForm *m_materialsPanel;
    WxQcForm *m_jigglePanel;
};

class App final : public wxApp {
#if defined(__WXGTK__) && !wxUSE_GLCANVAS_EGL
    bool Initialize(int &argc, wxChar **argv) override
    {
        // wxGTK's GLX build needs X11 (XWayland on a Wayland desktop).
        if (!wxGetEnv("GDK_BACKEND", nullptr))
            wxSetEnv("GDK_BACKEND", "x11");
        return wxApp::Initialize(argc, argv);
    }
#endif

    void OnInitCmdLine(wxCmdLineParser &parser) override
    {
        wxApp::OnInitCmdLine(parser);
        parser.AddParam("SFM directory", wxCMD_LINE_VAL_STRING, wxCMD_LINE_PARAM_OPTIONAL);
        parser.AddParam("model.mdl", wxCMD_LINE_VAL_STRING, wxCMD_LINE_PARAM_OPTIONAL);
    }

    bool OnCmdLineParsed(wxCmdLineParser &parser) override
    {
        if (parser.GetParamCount() > 0) {
            try {
                m_shaders = Viewer::ShaderDirectory(parser.GetParam(0));
            } catch (const std::exception &error) {
                wxLogError("%s", wxString::FromUTF8(error.what()));
                return false;
            }
        }
        if (parser.GetParamCount() > 1)
            m_model = parser.GetParam(1);
        return true;
    }

    bool OnInit() override
    {
        if (!wxApp::OnInit())
            return false;
        auto *viewer = new Viewer(std::move(m_shaders));
        viewer->Show();
        if (!m_model.empty())
            viewer->CallAfter([viewer, path = m_model] { viewer->Open(path); });
        return true;
    }

    std::string m_shaders;
    wxString m_model;
};
} // namespace

wxIMPLEMENT_APP(App);
