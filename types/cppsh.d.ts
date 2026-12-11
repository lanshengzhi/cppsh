declare module "cppsh" {
  export interface Signal<T> {
    (): T;
    set(value: T): T;
    update(fn: (prev: T) => T): T;
  }

  export type Accessor<T> = () => T;

  export function signal<T>(initial: T): Signal<T>;
  export function computed<T>(fn: () => T): Accessor<T>;
  export function effect(fn: () => void): void;
  export function batch<T>(fn: () => T): T;
  export function untracked<T>(fn: () => T): T;
  export function cleanup(fn: () => void): void;
  export function mount(root: () => JSX.Element): void;

  export type Dimension = number | `${number}%` | `${number}px` | "auto";

  export interface AnimExpr {
    readonly __cppsh_anim_id: number;
  }

  export interface AnimValue extends AnimExpr {
    set(value: number): void;
    stop(): void;
    interpolate(
      inputRange: [number, number],
      outputRange: [number, number],
      options?: { clamp?: boolean }
    ): AnimExpr;
  }

  export const Animated: {
    value(initial?: number): AnimValue;
    timing(
      val: AnimValue,
      config: { toValue: number; duration?: number; easing?: "linear" | "ease-in" | "ease-out" | "ease-in-out" }
    ): void;
    spring(
      val: AnimValue,
      config: { toValue: number; stiffness?: number; damping?: number; mass?: number }
    ): void;
  };

  export interface TransformStyle {
    translateX?: number | AnimExpr;
    translateY?: number | AnimExpr;
    scale?: number | AnimExpr;
    rotate?: number | AnimExpr;
  }

  export interface Style {
    flex?: number;
    flexGrow?: number;
    flexShrink?: number;
    flexDirection?: "row" | "column" | "row-reverse" | "column-reverse";
    justifyContent?:
      | "flex-start"
      | "center"
      | "flex-end"
      | "space-between"
      | "space-around"
      | "space-evenly";
    alignItems?: "stretch" | "flex-start" | "center" | "flex-end" | "baseline";
    alignSelf?: "auto" | "stretch" | "flex-start" | "center" | "flex-end" | "baseline";
    flexWrap?: "nowrap" | "wrap" | "wrap-reverse";
    gap?: number;
    rowGap?: number;
    columnGap?: number;
    width?: Dimension;
    height?: Dimension;
    minWidth?: Dimension;
    maxWidth?: Dimension;
    minHeight?: Dimension;
    maxHeight?: Dimension;
    padding?: number;
    paddingHorizontal?: number;
    paddingVertical?: number;
    paddingTop?: number;
    paddingRight?: number;
    paddingBottom?: number;
    paddingLeft?: number;
    margin?: number;
    marginHorizontal?: number;
    marginVertical?: number;
    marginTop?: number;
    marginRight?: number;
    marginBottom?: number;
    marginLeft?: number;
    backgroundColor?: string;
    borderRadius?: number;
    borderWidth?: number;
    borderColor?: string;
    opacity?: number | AnimExpr;
    transform?: TransformStyle;
    color?: string;
    fontSize?: number;
    fontWeight?: "normal" | "bold" | 400 | 500 | 600 | 700;
    lineHeight?: number;
    textAlign?: "left" | "center" | "right";
    fontFamily?: string;
  }

  export interface ViewProps {
    style?: Style;
    onPress?: () => void;
    children?: JSX.Children;
  }

  export interface TextProps {
    style?: Style;
    children?: JSX.Children;
  }

  export interface ScrollEvent {
    x: number;
    y: number;
    viewportWidth: number;
    viewportHeight: number;
  }

  export interface ScrollProps {
    style?: Style;
    horizontal?: boolean;
    showsIndicator?: boolean;
    onScroll?: (event: ScrollEvent) => void;
    children?: JSX.Children;
  }

  export interface InputProps {
    style?: Style;
    value?: string;
    placeholder?: string;
    placeholderTextColor?: string;
    editable?: boolean;
    secureTextEntry?: boolean;
    onChangeText?: (text: string) => void;
    onSubmit?: (text: string) => void;
  }

  export interface ImageProps {
    style?: Style;
    source: string | { uri: string };
    resizeMode?: "cover" | "contain" | "stretch" | "center";
  }

  export interface OverlayProps {
    style?: Style;
    modal?: boolean;
    dismissOnOutsidePress?: boolean;
    backdropColor?: string;
    onDismiss?: () => void;
    children?: JSX.Children;
  }

  export interface NativeProps {
    component: string;
    props?: Record<string, unknown>;
    style?: Style;
    onNativeEvent?: (event: Record<string, unknown>) => void;
  }

  export const Clipboard: {
    writeText(text: string): Promise<void>;
    readText(): Promise<string>;
  };

  export interface ListProps<T> {
    data: readonly T[];
    itemHeight: number;
    overscan?: number;
    estimatedViewportHeight?: number;
    style?: Style;
    onScroll?: (event: ScrollEvent) => void;
    renderItem?: (item: () => T, index: () => number) => JSX.Element;
    children?: (item: () => T, index: () => number) => JSX.Element;
  }

  export function View(props: ViewProps): JSX.Element;
  export function Text(props: TextProps): JSX.Element;
  export function Scroll(props: ScrollProps): JSX.Element;
  export function Input(props: InputProps): JSX.Element;
  export function Image(props: ImageProps): JSX.Element;
  export function Overlay(props: OverlayProps): JSX.Element;
  export function Native(props: NativeProps): JSX.Element;
  export function List<T>(props: ListProps<T>): JSX.Element;
}

declare module "cppsh/desktop" {
  export interface KeyEvent {
    key: string;
    ctrl: boolean;
    shift: boolean;
    alt: boolean;
    meta: boolean;
  }

  export interface WindowProps {
    id?: string;
    title?: string;
    width?: number;
    height?: number;
    onClose?: () => void;
    onKeyDown?: (event: KeyEvent) => void;
    children?: (() => JSX.Element) | JSX.Children;
  }

  export function Window(props: WindowProps): JSX.Element;
}

interface FetchResponse {
  ok: boolean;
  status: number;
  statusText: string;
  headers: Record<string, string>;
  text(): Promise<string>;
  json<T = unknown>(): Promise<T>;
}

declare function fetch(
  url: string,
  init?: { method?: string; headers?: Record<string, string>; body?: string }
): Promise<FetchResponse>;
declare function setTimeout(fn: () => void, ms?: number): number;
declare function clearTimeout(id: number): void;
declare function setInterval(fn: () => void, ms?: number): number;
declare function clearInterval(id: number): void;

declare namespace JSX {
  type Element = unknown;
  type Children =
    | Element
    | string
    | number
    | boolean
    | null
    | undefined
    | (() => Children)
    | Children[];

  interface ElementChildrenAttribute {
    children: {};
  }

  interface IntrinsicElements {}
}

declare function If<T>(props: {
  when: T;
  else?: JSX.Children;
  children?: JSX.Children | ((value: () => NonNullable<T>) => JSX.Element);
}): JSX.Element;

declare function Each<T>(props: {
  of: readonly T[];
  key?: (item: T, index: number) => string | number;
  children: (item: () => T, index: () => number) => JSX.Element;
}): JSX.Element;
