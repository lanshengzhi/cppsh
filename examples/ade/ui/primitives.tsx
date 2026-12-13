import {
  Icon,
  Popover,
  Text,
  View,
  type ElementHandle,
  type ElementRef,
  type PopoverPlacement,
  type Style,
  type StyleProp,
  type TooltipProp,
} from "cppsh";
import { ICONS } from "../icons";
import { theme } from "../store";

export type ButtonVariant =
  | "surface"
  | "ghost"
  | "primary"
  | "soft"
  | "success"
  | "warning"
  | "danger"
  | "dangerSolid";

export type ButtonSize = "xs" | "sm" | "md";

export interface ButtonProps {
  label?: string;
  icon?: string;
  trailingIcon?: string;
  trailingText?: string;
  iconColor?: string;
  variant?: ButtonVariant;
  size?: ButtonSize;
  active?: boolean;
  disabled?: boolean;
  focusable?: boolean;
  pill?: boolean;
  tooltip?: TooltipProp;
  ref?: ElementRef;
  style?: StyleProp;
  onPress?: () => void;
  children?: JSX.Children;
}

function buttonMetrics(size: ButtonSize): {
  px: number;
  py: number;
  radius: number;
  fontSize: number;
  iconSize: number;
  gap: number;
} {
  if (size === "xs") return { px: 7, py: 3, radius: 5, fontSize: 10, iconSize: 10, gap: 4 };
  if (size === "md") return { px: 12, py: 6, radius: 7, fontSize: 12, iconSize: 12, gap: 6 };
  return { px: 9, py: 4, radius: 6, fontSize: 11, iconSize: 11, gap: 5 };
}

function buttonColors(variant: ButtonVariant, active: boolean): {
  bg: string;
  hoverBg: string;
  activeBg: string;
  border: string;
  hoverBorder: string;
  fg: string;
} {
  const t = theme();
  if (variant === "primary") {
    return {
      bg: t.accent,
      hoverBg: t.accentHover,
      activeBg: t.accentPressed,
      border: t.accent,
      hoverBorder: t.accentHover,
      fg: "#ffffff",
    };
  }
  if (variant === "dangerSolid") {
    return {
      bg: t.danger,
      hoverBg: t.dangerHover,
      activeBg: t.danger,
      border: t.danger,
      hoverBorder: t.dangerHover,
      fg: "#ffffff",
    };
  }
  if (variant === "soft" || active) {
    return {
      bg: t.accentSoft,
      hoverBg: t.accentSoftHover,
      activeBg: t.bgActiveHover,
      border: t.accent,
      hoverBorder: t.accent,
      fg: t.accentText,
    };
  }
  if (variant === "success") {
    return {
      bg: t.successSoft,
      hoverBg: t.successSoftHover,
      activeBg: t.successSoftHover,
      border: t.success,
      hoverBorder: t.success,
      fg: t.success,
    };
  }
  if (variant === "warning") {
    return {
      bg: t.warningSoft,
      hoverBg: t.warningSoftHover,
      activeBg: t.warningSoftHover,
      border: t.warning,
      hoverBorder: t.warning,
      fg: t.warning,
    };
  }
  if (variant === "danger") {
    return {
      bg: t.dangerSoft,
      hoverBg: t.dangerSoftHover,
      activeBg: t.dangerSoftHover,
      border: t.danger,
      hoverBorder: t.danger,
      fg: t.danger,
    };
  }
  if (variant === "ghost") {
    return {
      bg: "transparent",
      hoverBg: t.bgHover,
      activeBg: t.bgPressed,
      border: "transparent",
      hoverBorder: "transparent",
      fg: t.textSecondary,
    };
  }
  return {
    bg: t.bgCardAlt,
    hoverBg: t.bgHover,
    activeBg: t.bgPressed,
    border: t.borderSubtle,
    hoverBorder: t.borderHover,
    fg: t.textSecondary,
  };
}

export function Button(props: ButtonProps) {
  const variant = () => props.variant ?? "surface";
  const size = () => props.size ?? "sm";
  const active = () => Boolean(props.active);
  const disabled = () => Boolean(props.disabled);
  const metrics = () => buttonMetrics(size());
  const colors = () => buttonColors(variant(), active());

  const baseStyle = (): Style => {
    const m = metrics();
    const c = colors();
    return {
      flexDirection: "row",
      alignItems: "center",
      justifyContent: "center",
      gap: m.gap,
      paddingHorizontal: m.px,
      paddingVertical: m.py,
      borderRadius: props.pill ? 999 : m.radius,
      backgroundColor: c.bg,
      borderWidth: variant() === "ghost" ? 0 : 1,
      borderColor: c.border,
      transition: "background-color 120ms ease-out, border-color 120ms ease-out, opacity 120ms ease-out, outline-color 120ms ease-out",
      focusable: props.focusable ?? true,
      cursor: disabled() ? "not-allowed" : "pointer",
    };
  };

  return (
    <View
      ref={props.ref}
      disabled={disabled()}
      tooltip={props.tooltip}
      onPress={props.onPress}
      hoverStyle={{
        backgroundColor: colors().hoverBg,
        borderColor: colors().hoverBorder,
      }}
      activeStyle={{
        backgroundColor: colors().activeBg,
      }}
      focusVisibleStyle={{
        outlineWidth: 2,
        outlineColor: theme().borderFocus,
        outlineOffset: 1,
      }}
      disabledStyle={{
        opacity: 0.45,
      }}
      style={[baseStyle(), props.style]}
    >
      <If when={Boolean(props.icon)}>
        <Icon
          svg={props.icon ?? ""}
          size={metrics().iconSize}
          color={props.iconColor ?? colors().fg}
        />
      </If>
      <If when={props.label !== undefined}>
        <Text
          style={{
            fontSize: metrics().fontSize,
            fontWeight:
              variant() === "primary" ||
              variant() === "dangerSolid" ||
              variant() === "soft" ||
              variant() === "success" ||
              variant() === "warning" ||
              variant() === "danger" ||
              active()
                ? 600
                : 500,
            color: colors().fg,
          }}
        >
          {props.label ?? ""}
        </Text>
      </If>
      {props.children}
      <If when={Boolean(props.trailingText)}>
        <Text style={{ fontSize: Math.max(9, metrics().fontSize - 2), color: colors().fg }}>
          {props.trailingText ?? ""}
        </Text>
      </If>
      <If when={Boolean(props.trailingIcon)}>
        <Icon
          svg={props.trailingIcon ?? ""}
          size={Math.max(9, metrics().iconSize - 1)}
          color={props.iconColor ?? colors().fg}
        />
      </If>
    </View>
  );
}

export interface IconButtonProps {
  svg: string;
  size?: ButtonSize;
  iconSize?: number;
  variant?: "ghost" | "surface" | "accent" | "danger";
  active?: boolean;
  disabled?: boolean;
  color?: string;
  tooltip?: TooltipProp;
  ref?: ElementRef;
  style?: StyleProp;
  onPress?: () => void;
}

export function IconButton(props: IconButtonProps) {
  const size = () => props.size ?? "sm";
  const variant = () => props.variant ?? "ghost";
  const active = () => Boolean(props.active);
  const disabled = () => Boolean(props.disabled);

  const pad = () => (size() === "xs" ? 3 : size() === "md" ? 7 : 5);
  const iconSz = () =>
    props.iconSize ?? (size() === "xs" ? 11 : size() === "md" ? 14 : 13);

  const bg = () => {
    const t = theme();
    if (active() || variant() === "accent") return t.accentSoft;
    if (variant() === "surface") return t.bgCard;
    return "transparent";
  };

  const hoverBg = () => {
    const t = theme();
    if (variant() === "danger") return t.dangerSoft;
    if (active() || variant() === "accent") return t.accentSoftHover;
    return t.bgHover;
  };

  const activeBg = () => {
    const t = theme();
    if (variant() === "danger") return t.dangerSoftHover;
    if (active() || variant() === "accent") return t.bgActiveHover;
    return t.bgPressed;
  };

  const borderColor = () => {
    const t = theme();
    if (active() || variant() === "accent") return t.accent;
    if (variant() === "surface") return t.borderSubtle;
    return "transparent";
  };

  const fg = () => {
    if (props.color) return props.color;
    const t = theme();
    if (variant() === "danger") return t.danger;
    if (active() || variant() === "accent") return t.accentText;
    return t.textSecondary;
  };

  return (
    <View
      ref={props.ref}
      disabled={disabled()}
      tooltip={props.tooltip}
      onPress={props.onPress}
      hoverStyle={{
        backgroundColor: hoverBg(),
        borderColor:
          variant() === "surface"
            ? theme().borderHover
            : active() || variant() === "accent"
              ? theme().accent
              : "transparent",
      }}
      activeStyle={{
        backgroundColor: activeBg(),
      }}
      focusVisibleStyle={{
        outlineWidth: 2,
        outlineColor: theme().borderFocus,
        outlineOffset: 1,
      }}
      disabledStyle={{
        opacity: 0.4,
      }}
      style={[
        {
          alignItems: "center",
          justifyContent: "center",
          padding: pad(),
          borderRadius: size() === "xs" ? 4 : 6,
          backgroundColor: bg(),
          borderWidth: variant() === "surface" || active() || variant() === "accent" ? 1 : 0,
          borderColor: borderColor(),
          transition: "background-color 120ms ease-out, border-color 120ms ease-out, opacity 120ms ease-out, outline-color 120ms ease-out",
          focusable: true,
          cursor: disabled() ? "not-allowed" : "pointer",
        },
        props.style,
      ]}
    >
      <Icon svg={props.svg} size={iconSz()} color={fg()} />
    </View>
  );
}

export type BadgeTone = "neutral" | "accent" | "success" | "warning" | "danger";

export interface BadgeProps {
  label: string;
  tone?: BadgeTone;
  icon?: string;
  pill?: boolean;
  style?: StyleProp;
}

export function Badge(props: BadgeProps) {
  const tone = () => props.tone ?? "neutral";
  const palette = () => {
    const t = theme();
    if (tone() === "accent") return { bg: t.accentSoft, border: t.accent, fg: t.accentText };
    if (tone() === "success") return { bg: t.successSoft, border: t.success, fg: t.success };
    if (tone() === "warning") return { bg: t.warningSoft, border: t.warning, fg: t.warning };
    if (tone() === "danger") return { bg: t.dangerSoft, border: t.danger, fg: t.danger };
    return { bg: t.bgCardAlt, border: t.borderSubtle, fg: t.textSecondary };
  };

  return (
    <View
      style={[
        {
          flexDirection: "row",
          alignItems: "center",
          gap: 4,
          paddingHorizontal: 7,
          paddingVertical: 2,
          borderRadius: props.pill ? 999 : 5,
          backgroundColor: palette().bg,
          borderWidth: 1,
          borderColor: palette().border,
        },
        props.style,
      ]}
    >
      <If when={Boolean(props.icon)}>
        <Icon svg={props.icon ?? ""} size={10} color={palette().fg} />
      </If>
      <Text style={{ fontSize: 10, fontWeight: 600, fontVariant: "tabular-nums", color: palette().fg }}>
        {props.label}
      </Text>
    </View>
  );
}

export function Kbd(props: { label: string; style?: StyleProp }) {
  return (
    <Text
      style={[
        {
          fontSize: 10,
          fontFamily: "monospace",
          color: theme().textSecondary,
          backgroundColor: theme().bgHover,
          borderWidth: 1,
          borderColor: theme().borderSubtle,
          paddingHorizontal: 5,
          paddingVertical: 1,
          borderRadius: 4,
        },
        props.style,
      ]}
    >
      {props.label}
    </Text>
  );
}

export function SectionLabel(props: { label: string; style?: StyleProp }) {
  return (
    <Text
      style={[
        {
          fontSize: 10,
          fontWeight: "bold",
          color: theme().textMuted,
          letterSpacing: 0.6,
          paddingHorizontal: 8,
          paddingVertical: 4,
        },
        props.style,
      ]}
    >
      {props.label}
    </Text>
  );
}

export interface MenuRowProps {
  label: string;
  description?: string;
  selected?: boolean;
  danger?: boolean;
  disabled?: boolean;
  icon?: string;
  shortcut?: string;
  onPress?: () => void;
  style?: StyleProp;
}

export function MenuRow(props: MenuRowProps) {
  const selected = () => Boolean(props.selected);
  const danger = () => Boolean(props.danger);
  const disabled = () => Boolean(props.disabled);

  return (
    <View
      disabled={disabled()}
      onPress={props.onPress}
      hoverStyle={{
        backgroundColor: selected()
          ? theme().bgActiveHover
          : danger()
            ? theme().dangerSoft
            : theme().bgHover,
      }}
      activeStyle={{
        backgroundColor: selected()
          ? theme().bgActiveHover
          : danger()
            ? theme().dangerSoftHover
            : theme().bgPressed,
      }}
      focusVisibleStyle={{
        outlineWidth: 2,
        outlineColor: theme().borderFocus,
        outlineOffset: -1,
      }}
      disabledStyle={{
        opacity: 0.45,
      }}
      style={[
        {
          flexDirection: "row",
          alignItems: "center",
          justifyContent: "space-between",
          paddingHorizontal: 8,
          paddingVertical: 6,
          borderRadius: 6,
          backgroundColor: selected() ? theme().bgActive : "transparent",
          gap: 8,
          transition: "background-color 100ms ease-out, outline-color 100ms ease-out",
          cursor: disabled() ? "not-allowed" : "pointer",
        },
        props.style,
      ]}
    >
      <View style={{ flexDirection: "row", alignItems: "center", gap: 7, flex: 1 }}>
        <If when={Boolean(props.icon)}>
          <Icon
            svg={props.icon ?? ""}
            size={12}
            color={
              danger()
                ? theme().danger
                : selected()
                  ? theme().accentText
                  : theme().textMuted
            }
          />
        </If>
        <View style={{ flex: 1, gap: 1 }}>
          <Text
            numberOfLines={1}
            ellipsizeMode="middle"
            style={{
              fontSize: 12,
              fontWeight: selected() ? 600 : 400,
              color: danger()
                ? theme().danger
                : selected()
                  ? theme().accentText
                  : theme().text,
            }}
          >
            {props.label}
          </Text>
          <If when={Boolean(props.description)}>
            <Text
              numberOfLines={1}
              ellipsizeMode="tail"
              style={{ fontSize: 10, color: theme().textMuted }}
            >
              {props.description ?? ""}
            </Text>
          </If>
        </View>
      </View>

      <If when={Boolean(props.shortcut)}>
        <Kbd label={props.shortcut ?? ""} />
      </If>

      <If when={selected()}>
        <Icon svg={ICONS.check} size={12} color={theme().accent} />
      </If>
    </View>
  );
}

export interface PopoverSurfaceProps {
  anchor: ElementHandle | null;
  placement?: PopoverPlacement;
  offset?: number;
  viewportMargin?: number;
  dismissOnOutsidePress?: boolean;
  onDismiss?: () => void;
  style?: StyleProp;
  children?: JSX.Children;
}

export function PopoverSurface(props: PopoverSurfaceProps) {
  return (
    <Popover
      anchor={props.anchor}
      placement={props.placement ?? "bottom-start"}
      offset={props.offset ?? 6}
      viewportMargin={props.viewportMargin ?? 8}
      dismissOnOutsidePress={props.dismissOnOutsidePress ?? true}
      onDismiss={props.onDismiss}
      style={[
        {
          backgroundColor: theme().bgCard,
          borderRadius: 10,
          borderWidth: 1,
          borderColor: theme().border,
          padding: 6,
          gap: 2,
          boxShadow: theme().shadowPopover,
        },
        props.style,
      ]}
    >
      {props.children}
    </Popover>
  );
}
