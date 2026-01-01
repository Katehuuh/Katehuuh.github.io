#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class AMwhSculptPlayerController;
class SHorizontalBox;

/**
 * The Creator's viewport toolbar (SMetaHumanCharacterEditorViewportToolBar): Preview Material, Environment, Camera, Level of Detail,
 * Rendering Quality, View Modes, Debug and the Overlay toggle, each opening its menu under the button, as one row at the top of the picture
 * beside the panel; and the history's two arrows (Undo, Redo) at the top left. The engine's menus are Slate windows; the web has one window,
 * so these open inside the page's own viewport.
 */
class SMwhViewportBar : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhViewportBar) {}
		SLATE_ARGUMENT(TWeakObjectPtr<AMwhSculptPlayerController>, Controller)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	/** The pointer is over a button, a menu or the menu's click catcher */
	bool IsPointerOver() const;
	/** The row's box in screen pixels (handles under it are neither drawn nor picked); invalid until it was laid out */
	FBox2D GetRowRect() const;
	/** Closes the open menu (a click elsewhere, the Escape key) */
	void CloseMenu();
	bool IsMenuOpen() const { return Open != EMenu::None; }
	/** Opens a menu by index for scripts and checks (1 Material, 2 Environment, 3 Camera, 4 LOD, 5 Quality, 6 View Modes, 7 Debug, 8 History; 0 closes) */
	void OpenMenu(int32 Index);

private:
	enum class EMenu : uint8 { None, Material, Environment, Camera, Lod, Quality, ViewModes, Debug, History };
	EMenu Open = EMenu::None;
	TWeakObjectPtr<AMwhSculptPlayerController> Controller;
	TSharedPtr<SHorizontalBox> Row;
	/** Undo, Redo, History and Compare, top left */
	TSharedPtr<SHorizontalBox> HistoryRow;
	TSharedPtr<SWidget> Catcher;
	TSharedPtr<class SMwhAnimBar> Anim;
	TArray<TWeakPtr<SWidget>> Popups;
	TMap<uint8, TWeakPtr<SWidget>> Buttons;
	/** The colour editor inside the Environment menu is open */
	bool bBackgroundPicker = false;
	/** It: made once with the menus, so each opening tells it the colour that Cancel puts back */
	TWeakPtr<class SMwhColorPicker> BackgroundPicker;
	/** Opens or closes it (closed by a click elsewhere keeps the colour, as OK does) */
	void ShowBackgroundPicker(bool bShow);

	TSharedRef<SWidget> MakeButton(EMenu Menu, const FText& Tip, const TAttribute<FText>& Label, const TAttribute<FString>& Icon, bool bIconOnly = false);
	TSharedRef<SWidget> MakePopup(EMenu Menu);
	TSharedRef<SWidget> PopupFor(EMenu Menu);
	/** A menu row: a radio dot or tick when Selected, greyed when not Enabled */
	TSharedRef<SWidget> MenuRow(const FText& Label, TFunction<bool()> Selected, TFunction<void()> Action, bool bCheck = false,
		TFunction<bool()> Enabled = nullptr, const FText& Tip = FText::GetEmpty());
	TSharedRef<SWidget> MenuHeader(const FText& Label);
	TSharedRef<SWidget> EnvironmentMenu();
	TSharedRef<SWidget> CameraMenu();
	/** A number of the Camera menu, with as many decimals as it has, up to Decimals; MaxText: written instead of the highest one */
	TSharedRef<SWidget> NumberRow(const FText& Label, TFunction<float()> Get, TFunction<void(float)> Set, float Min, float Max, int32 Decimals,
		const FText& Tip, float SliderExponent = 1.f, const FText& MaxText = FText::GetEmpty());
};
