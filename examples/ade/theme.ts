export interface SyntaxPalette {
  keyword: string;
  string: string;
  comment: string;
  number: string;
  type: string;
  function: string;
  operator: string;
  punctuation: string;
  plain: string;
}

export interface ThemePalette {
  mode: "dark" | "light";
  bg: string;
  bgTitlebar: string;
  bgSidebar: string;
  bgInspector: string;
  bgCard: string;
  bgCardAlt: string;
  bgComposer: string;
  bgMessageUser: string;
  bgSurfaceRaised: string;
  bgCode: string;
  bgHover: string;
  bgPressed: string;
  bgActive: string;
  bgActiveHover: string;
  bgOverlayBackdrop: string;
  border: string;
  borderHover: string;
  borderSubtle: string;
  borderFocus: string;
  text: string;
  textSecondary: string;
  textMuted: string;
  textTertiary: string;
  accent: string;
  accentHover: string;
  accentPressed: string;
  accentSoft: string;
  accentSoftHover: string;
  accentText: string;
  success: string;
  successSoft: string;
  successSoftHover: string;
  warning: string;
  warningSoft: string;
  warningSoftHover: string;
  danger: string;
  dangerHover: string;
  dangerSoft: string;
  dangerSoftHover: string;
  diffAddBorder: string;
  diffAddBg: string;
  diffDelBorder: string;
  diffDelBg: string;
  selection: string;
  caret: string;
  inlineCodeBg: string;
  inlinePillBg: string;
  inlinePillHoverBg: string;
  shadowPopover: string;
  shadowModal: string;
  shadowComposer: string;
  syntax: SyntaxPalette;
}

/**
 * t3code-inspired dark palette:
 * Deep obsidian canvas (#09090b), raised neutral-950 cards/composer (#111114),
 * quiet translucent hairline borders, and restrained indigo-blue accents.
 */
export const DARK_THEME: ThemePalette = {
  mode: "dark",
  bg: "#09090b",
  bgTitlebar: "#09090b",
  bgSidebar: "#0e0e11",
  bgInspector: "#0e0e11",
  bgCard: "#131316",
  bgCardAlt: "#18181c",
  bgComposer: "#131317",
  bgMessageUser: "#1c1c21",
  bgSurfaceRaised: "#141418",
  bgCode: "#0c0c0f",
  bgHover: "rgba(255, 255, 255, 0.055)",
  bgPressed: "rgba(255, 255, 255, 0.095)",
  bgActive: "rgba(255, 255, 255, 0.085)",
  bgActiveHover: "rgba(255, 255, 255, 0.12)",
  bgOverlayBackdrop: "rgba(0, 0, 0, 0.68)",
  border: "rgba(255, 255, 255, 0.095)",
  borderHover: "rgba(255, 255, 255, 0.17)",
  borderSubtle: "rgba(255, 255, 255, 0.06)",
  borderFocus: "#4f7df3",
  text: "#f4f4f5",
  textSecondary: "#a1a1aa",
  textMuted: "#71717a",
  textTertiary: "#52525b",
  accent: "#4f7df3",
  accentHover: "#638ef7",
  accentPressed: "#3b6ae0",
  accentSoft: "rgba(79, 125, 243, 0.14)",
  accentSoftHover: "rgba(79, 125, 243, 0.22)",
  accentText: "#8fb2ff",
  success: "#34d399",
  successSoft: "rgba(52, 211, 153, 0.13)",
  successSoftHover: "rgba(52, 211, 153, 0.22)",
  warning: "#fbbf24",
  warningSoft: "rgba(251, 191, 36, 0.13)",
  warningSoftHover: "rgba(251, 191, 36, 0.22)",
  danger: "#f87171",
  dangerHover: "#ef4444",
  dangerSoft: "rgba(248, 113, 113, 0.14)",
  dangerSoftHover: "rgba(248, 113, 113, 0.22)",
  diffAddBorder: "#34d399",
  diffAddBg: "rgba(52, 211, 153, 0.10)",
  diffDelBorder: "#f87171",
  diffDelBg: "rgba(248, 113, 113, 0.10)",
  selection: "rgba(99, 142, 247, 0.30)",
  caret: "#8fb2ff",
  inlineCodeBg: "rgba(255, 255, 255, 0.075)",
  inlinePillBg: "rgba(79, 125, 243, 0.13)",
  inlinePillHoverBg: "rgba(79, 125, 243, 0.24)",
  shadowPopover: "0 12px 32px rgba(0, 0, 0, 0.62)",
  shadowModal: "0 20px 50px rgba(0, 0, 0, 0.72)",
  shadowComposer: "0 8px 28px rgba(0, 0, 0, 0.45)",
  syntax: {
    keyword: "#c084fc",
    string: "#86efac",
    comment: "#71717a",
    number: "#93c5fd",
    type: "#fdba74",
    function: "#67e8f9",
    operator: "#f472b6",
    punctuation: "#a1a1aa",
    plain: "#e4e4e7",
  },
};

/**
 * t3code-inspired light palette:
 * Quiet zinc-25 canvas (#fafafa), zinc-50 sidebar (#f4f4f5), crisp white
 * raised cards & composer, zinc-200 hairline borders, soft neutral message pill.
 */
export const LIGHT_THEME: ThemePalette = {
  mode: "light",
  bg: "#fafafa",
  bgTitlebar: "#fafafa",
  bgSidebar: "#f4f4f5",
  bgInspector: "#f4f4f5",
  bgCard: "#ffffff",
  bgCardAlt: "#f4f4f5",
  bgComposer: "#ffffff",
  bgMessageUser: "#ececef",
  bgSurfaceRaised: "#ffffff",
  bgCode: "#f4f4f5",
  bgHover: "rgba(24, 24, 27, 0.045)",
  bgPressed: "rgba(24, 24, 27, 0.08)",
  bgActive: "#ffffff",
  bgActiveHover: "#ffffff",
  bgOverlayBackdrop: "rgba(24, 24, 27, 0.36)",
  border: "#e4e4e7",
  borderHover: "#d4d4d8",
  borderSubtle: "#ececef",
  borderFocus: "#3b6ae0",
  text: "#18181b",
  textSecondary: "#52525b",
  textMuted: "#71717a",
  textTertiary: "#a1a1aa",
  accent: "#3b6ae0",
  accentHover: "#2f5ad0",
  accentPressed: "#244ab8",
  accentSoft: "rgba(59, 106, 224, 0.10)",
  accentSoftHover: "rgba(59, 106, 224, 0.17)",
  accentText: "#2f5ad0",
  success: "#16a34a",
  successSoft: "rgba(22, 163, 74, 0.10)",
  successSoftHover: "rgba(22, 163, 74, 0.18)",
  warning: "#d97706",
  warningSoft: "rgba(217, 119, 6, 0.10)",
  warningSoftHover: "rgba(217, 119, 6, 0.18)",
  danger: "#dc2626",
  dangerHover: "#b91c1c",
  dangerSoft: "rgba(220, 38, 38, 0.10)",
  dangerSoftHover: "rgba(220, 38, 38, 0.18)",
  diffAddBorder: "#16a34a",
  diffAddBg: "rgba(22, 163, 74, 0.08)",
  diffDelBorder: "#dc2626",
  diffDelBg: "rgba(220, 38, 38, 0.08)",
  selection: "rgba(59, 106, 224, 0.20)",
  caret: "#3b6ae0",
  inlineCodeBg: "#ebebee",
  inlinePillBg: "rgba(59, 106, 224, 0.09)",
  inlinePillHoverBg: "rgba(59, 106, 224, 0.16)",
  shadowPopover: "0 10px 28px rgba(24, 24, 27, 0.12)",
  shadowModal: "0 18px 42px rgba(24, 24, 27, 0.18)",
  shadowComposer: "0 6px 20px rgba(24, 24, 27, 0.06)",
  syntax: {
    keyword: "#7c3aed",
    string: "#15803d",
    comment: "#71717a",
    number: "#1d4ed8",
    type: "#c2410c",
    function: "#0e7490",
    operator: "#be185d",
    punctuation: "#52525b",
    plain: "#18181b",
  },
};
