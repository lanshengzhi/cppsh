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
  syntax: SyntaxPalette;
}

export const DARK_THEME: ThemePalette = {
  mode: "dark",
  bg: "#0d1117",
  bgTitlebar: "#0a0d12",
  bgSidebar: "#11161f",
  bgInspector: "#11161f",
  bgCard: "#161c26",
  bgCardAlt: "#131922",
  bgComposer: "#151b24",
  bgCode: "#0b0f15",
  bgHover: "#1c2432",
  bgPressed: "#232e40",
  bgActive: "#1d2a3d",
  bgActiveHover: "#24354d",
  bgOverlayBackdrop: "rgba(5, 8, 13, 0.62)",
  border: "#263142",
  borderHover: "#384862",
  borderSubtle: "#1c2430",
  borderFocus: "#58a6ff",
  text: "#e6edf3",
  textSecondary: "#b1bac4",
  textMuted: "#7d8590",
  accent: "#58a6ff",
  accentHover: "#6cb1ff",
  accentPressed: "#4594f0",
  accentSoft: "rgba(88, 166, 255, 0.16)",
  accentSoftHover: "rgba(88, 166, 255, 0.24)",
  accentText: "#79c0ff",
  success: "#3fb950",
  successSoft: "rgba(63, 185, 80, 0.16)",
  successSoftHover: "rgba(63, 185, 80, 0.25)",
  warning: "#d29922",
  warningSoft: "rgba(210, 153, 34, 0.16)",
  warningSoftHover: "rgba(210, 153, 34, 0.25)",
  danger: "#f85149",
  dangerHover: "#ff665e",
  dangerSoft: "rgba(248, 81, 73, 0.16)",
  dangerSoftHover: "rgba(248, 81, 73, 0.26)",
  diffAddBorder: "#3fb950",
  diffAddBg: "rgba(63, 185, 80, 0.10)",
  diffDelBorder: "#f85149",
  diffDelBg: "rgba(248, 81, 73, 0.10)",
  selection: "rgba(88, 166, 255, 0.34)",
  caret: "#58a6ff",
  inlineCodeBg: "#212936",
  inlinePillBg: "rgba(88, 166, 255, 0.14)",
  inlinePillHoverBg: "rgba(88, 166, 255, 0.26)",
  shadowPopover: "0 10px 28px rgba(0, 0, 0, 0.48)",
  shadowModal: "0 16px 40px rgba(0, 0, 0, 0.60)",
  syntax: {
    keyword: "#ff7b72",
    string: "#7ee787",
    comment: "#8b949e",
    number: "#79c0ff",
    type: "#ffa657",
    function: "#d2a8ff",
    operator: "#ff7b72",
    punctuation: "#c9d1d9",
    plain: "#e6edf3",
  },
};

export const LIGHT_THEME: ThemePalette = {
  mode: "light",
  bg: "#f6f8fa",
  bgTitlebar: "#eef1f5",
  bgSidebar: "#ffffff",
  bgInspector: "#ffffff",
  bgCard: "#ffffff",
  bgCardAlt: "#f3f6fa",
  bgComposer: "#ffffff",
  bgCode: "#f0f3f7",
  bgHover: "#eaeef3",
  bgPressed: "#dde3ea",
  bgActive: "#ddf4ff",
  bgActiveHover: "#cdeaff",
  bgOverlayBackdrop: "rgba(15, 23, 42, 0.38)",
  border: "#d0d7de",
  borderHover: "#afb8c1",
  borderSubtle: "#e4e9ef",
  borderFocus: "#0969da",
  text: "#1f2328",
  textSecondary: "#424a53",
  textMuted: "#656d76",
  accent: "#0969da",
  accentHover: "#0559c2",
  accentPressed: "#044aa0",
  accentSoft: "rgba(9, 105, 218, 0.12)",
  accentSoftHover: "rgba(9, 105, 218, 0.20)",
  accentText: "#0550ae",
  success: "#1a7f37",
  successSoft: "rgba(26, 127, 55, 0.12)",
  successSoftHover: "rgba(26, 127, 55, 0.20)",
  warning: "#9a6700",
  warningSoft: "rgba(154, 103, 0, 0.12)",
  warningSoftHover: "rgba(154, 103, 0, 0.20)",
  danger: "#cf222e",
  dangerHover: "#b51c27",
  dangerSoft: "rgba(207, 34, 46, 0.12)",
  dangerSoftHover: "rgba(207, 34, 46, 0.20)",
  diffAddBorder: "#1a7f37",
  diffAddBg: "rgba(26, 127, 55, 0.08)",
  diffDelBorder: "#cf222e",
  diffDelBg: "rgba(207, 34, 46, 0.08)",
  selection: "rgba(9, 105, 218, 0.24)",
  caret: "#0969da",
  inlineCodeBg: "#e8edf3",
  inlinePillBg: "rgba(9, 105, 218, 0.10)",
  inlinePillHoverBg: "rgba(9, 105, 218, 0.18)",
  shadowPopover: "0 10px 26px rgba(15, 23, 42, 0.16)",
  shadowModal: "0 16px 38px rgba(15, 23, 42, 0.24)",
  syntax: {
    keyword: "#cf222e",
    string: "#116329",
    comment: "#6e7781",
    number: "#0550ae",
    type: "#953800",
    function: "#8250df",
    operator: "#cf222e",
    punctuation: "#57606a",
    plain: "#1f2328",
  },
};
