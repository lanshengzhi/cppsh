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
  bgActive: string;
  bgOverlayBackdrop: string;
  border: string;
  borderSubtle: string;
  borderFocus: string;
  text: string;
  textSecondary: string;
  textMuted: string;
  accent: string;
  accentSoft: string;
  accentText: string;
  success: string;
  successSoft: string;
  warning: string;
  warningSoft: string;
  danger: string;
  dangerSoft: string;
  diffAddBorder: string;
  diffAddBg: string;
  diffDelBorder: string;
  diffDelBg: string;
  selection: string;
  caret: string;
  inlineCodeBg: string;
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
  bgActive: "#1d2a3d",
  bgOverlayBackdrop: "rgba(5, 8, 13, 0.62)",
  border: "#263142",
  borderSubtle: "#1c2430",
  borderFocus: "#58a6ff",
  text: "#e6edf3",
  textSecondary: "#b1bac4",
  textMuted: "#7d8590",
  accent: "#58a6ff",
  accentSoft: "rgba(88, 166, 255, 0.16)",
  accentText: "#79c0ff",
  success: "#3fb950",
  successSoft: "rgba(63, 185, 80, 0.16)",
  warning: "#d29922",
  warningSoft: "rgba(210, 153, 34, 0.16)",
  danger: "#f85149",
  dangerSoft: "rgba(248, 81, 73, 0.16)",
  diffAddBorder: "#3fb950",
  diffAddBg: "rgba(63, 185, 80, 0.10)",
  diffDelBorder: "#f85149",
  diffDelBg: "rgba(248, 81, 73, 0.10)",
  selection: "rgba(88, 166, 255, 0.34)",
  caret: "#58a6ff",
  inlineCodeBg: "#212936",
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
  bgActive: "#ddf4ff",
  bgOverlayBackdrop: "rgba(15, 23, 42, 0.38)",
  border: "#d0d7de",
  borderSubtle: "#e4e9ef",
  borderFocus: "#0969da",
  text: "#1f2328",
  textSecondary: "#424a53",
  textMuted: "#656d76",
  accent: "#0969da",
  accentSoft: "rgba(9, 105, 218, 0.12)",
  accentText: "#0550ae",
  success: "#1a7f37",
  successSoft: "rgba(26, 127, 55, 0.12)",
  warning: "#9a6700",
  warningSoft: "rgba(154, 103, 0, 0.12)",
  danger: "#cf222e",
  dangerSoft: "rgba(207, 34, 46, 0.12)",
  diffAddBorder: "#1a7f37",
  diffAddBg: "rgba(26, 127, 55, 0.08)",
  diffDelBorder: "#cf222e",
  diffDelBg: "rgba(207, 34, 46, 0.08)",
  selection: "rgba(9, 105, 218, 0.24)",
  caret: "#0969da",
  inlineCodeBg: "#e8edf3",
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
