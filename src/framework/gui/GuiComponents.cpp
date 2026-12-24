#include "framework/gui/GuiComponents.h"

#include "framework/SceneSerializer.h"
#include "framework/gui/UIButton.h"
#include "framework/gui/UIImage.h"
#include "framework/gui/UILayout.h"
#include "framework/gui/UIRoot.h"
#include "framework/gui/UIScrollRect.h"
#include "framework/gui/UISlider.h"
#include "framework/gui/UIStackLayout.h"
#include "framework/gui/UIText.h"
#include "framework/gui/UIToggle.h"

namespace gs::gui {

void RegisterGuiComponents() {
    SceneSerializer::Register<UIRoot>();
    SceneSerializer::Register<UILayout>();
    SceneSerializer::Register<UIImage>();
    SceneSerializer::Register<UIText>();
    SceneSerializer::Register<UIButton>();
    SceneSerializer::Register<UIToggle>();
    SceneSerializer::Register<UIToggleGroup>();
    SceneSerializer::Register<UISlider>();
    SceneSerializer::Register<UIStackLayout>();
    SceneSerializer::Register<UIGridLayout>();
    SceneSerializer::Register<UIContentSizeFitter>();
    SceneSerializer::Register<UIRectMask>();
    SceneSerializer::Register<UIShadow>();
    SceneSerializer::Register<UIOutline>();
    SceneSerializer::Register<UIScrollRect>();
}

} // namespace gs::gui
