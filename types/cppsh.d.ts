declare module "cppsh" {
  export interface Signal<T> {
    (): T;
    set(value: T): T;
    update(fn: (prev: T) => T): T;
  }

  export type Accessor<T> = () => T;

  export interface Context<T> {
    (): T;
    Provider(props: { value: T; children?: JSX.Children }): JSX.Element;
  }

  export function signal<T>(initial: T): Signal<T>;
  export function computed<T>(fn: () => T): Accessor<T>;
  export function effect(fn: () => void): void;
  export function batch<T>(fn: () => T): T;
  export function untracked<T>(fn: () => T): T;
  export function cleanup(fn: () => void): void;
  export function mount(root: () => JSX.Element): void;
  export function context<T>(defaultValue: T): Context<T>;
  export function createContext<T>(defaultValue: T): Context<T>;

  export function ErrorBoundary(props: {
    fallback: JSX.Children | ((error: string, reset: () => void) => JSX.Element);
    children?: JSX.Children;
  }): JSX.Element;

  // Reactive environment signals
  export const windowSize: Accessor<{ width: number; height: number }>;
  export const colorScheme: Accessor<"light" | "dark">;
  export const scaleFactor: Accessor<number>;

  // Persistent key-value storage
  export const Storage: {
    get(key: string): string | null;
    set(key: string, value: string): void;
    remove(key: string): void;
    clear(): void;
    keys(): string[];
  };

  export type Dimension = number | `${number}%` | `${number}px` | "auto";
  export interface CaretRect {
    x: number;
    y: number;
    width: number;
    height: number;
  }

  export interface MeasureResult {
    x: number;
    y: number;
    width: number;
    height: number;
    pageX: number;
    pageY: number;
    bounds: { x: number; y: number; width: number; height: number };
    pagePosition: { x: number; y: number };
  }

  export interface ScrollToOptions {
    x?: number;
    y?: number;
    animated?: boolean;
  }

  export interface ScrollToEndOptions {
    animated?: boolean;
  }

  export interface ScrollToIndexOptions {
    index: number;
    align?: "start" | "center" | "end" | "nearest";
    viewPosition?: number;
    offset?: number;
    animated?: boolean;
  }

  export interface InputSelection {
    start: number;
    end: number;
  }

  export interface InsertTextOptions {
    replaceStart?: number;
    replaceEnd?: number;
  }

  export interface InputHighlight {
    /** Inclusive UTF-16 start offset in the input value. */
    start: number;
    /** Exclusive UTF-16 end offset in the input value. */
    end: number;
    color?: string;
    backgroundColor?: string;
    fontWeight?: "normal" | "bold" | 400 | 500 | 600 | 700;
    underline?: boolean;
    borderRadius?: number;
    paddingHorizontal?: number;
  }

  export interface TooltipOptions {
    content: string;
    /** Hover delay in milliseconds (default 500ms; 300ms warm scrub grace period). */
    delay?: number;
    placement?: PopoverPlacement;
  }

  export type TooltipProp = string | TooltipOptions | null | undefined;

  export interface LayoutAnimationConfig {
    /** Frame interpolation duration in milliseconds (default 180ms). */
    duration?: number;
    easing?: "linear" | "ease-in" | "ease-out" | "ease-in-out";
  }

  export type AnimateLayoutProp = boolean | number | LayoutAnimationConfig;

  export type KeymapWhen = "always" | "editing" | "notEditing";

  export interface KeymapBinding {
    /** Accelerator string, e.g. `"mod+k"`, `"ctrl+shift+p"`, `"escape"`, `"alt+up"`. */
    keys: string;
    /** Restricts when this shortcut fires (`"always"` by default; `"notEditing"` skips when an `<Input>` is focused). */
    when?: KeymapWhen;
    /** Calls `ev.preventDefault()` automatically on match (default `true`). */
    preventDefault?: boolean;
    handler: (event: KeyEvent) => void;
  }

  export interface ElementHandle {
    focus(): void;
    blur(): void;
    setPointerCapture(pointerId?: number): void;
    releasePointerCapture(pointerId?: number): void;
    hasPointerCapture(pointerId?: number): boolean;
    getCaretRect(): CaretRect | null;
    /** Returns the current UTF-16 selection range for an `<Input>`, or `null`. */
    getSelection(): InputSelection | null;
    /** Programmatically moves the caret / selection on an `<Input>` (UTF-16 offsets). */
    setSelection(start: number, end?: number): void;
    /** Inserts or replaces text on an `<Input>` through the native undo stack and fires `onChangeText`. */
    insertText(text: string, options?: InsertTextOptions): void;
    measure(): MeasureResult | null;
    scrollTo(options: ScrollToOptions | number): void;
    scrollToEnd(options?: ScrollToEndOptions): void;
    scrollToIndex(options: ScrollToIndexOptions | number): void;
  }

  export type ElementRef =
    | ((el: ElementHandle) => void)
    | Signal<ElementHandle | null>
    | Signal<ElementHandle | undefined>
    | { current: ElementHandle | null }
    | Signal<unknown>;

  export interface KeyEvent {
    key: string;
    ctrl: boolean;
    shift: boolean;
    alt: boolean;
    meta: boolean;
    repeat: boolean;
    target: ElementHandle;
    currentTarget: ElementHandle;
    readonly defaultPrevented: boolean;
    preventDefault(): void;
    stopPropagation(): void;
  }

  export type CursorStyle =
    | "auto"
    | "default"
    | "pointer"
    | "text"
    | "col-resize"
    | "row-resize"
    | "grab"
    | "grabbing"
    | "not-allowed";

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

  export interface BoxShadowObject {
    offsetX?: number;
    offsetY?: number;
    blurRadius?: number;
    spreadRadius?: number;
    color: string;
    inset?: boolean;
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
    position?: "relative" | "absolute";
    top?: Dimension;
    right?: Dimension;
    bottom?: Dimension;
    left?: Dimension;
    zIndex?: number;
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
    /** CSS `linear-gradient(...)` or `"none"` rendered natively via GskLinearGradientNode. */
    backgroundImage?: string;
    borderRadius?: number;
    borderTopLeftRadius?: number;
    borderTopRightRadius?: number;
    borderBottomRightRadius?: number;
    borderBottomLeftRadius?: number;
    borderWidth?: number;
    borderTopWidth?: number;
    borderRightWidth?: number;
    borderBottomWidth?: number;
    borderLeftWidth?: number;
    borderColor?: string;
    borderTopColor?: string;
    borderRightColor?: string;
    borderBottomColor?: string;
    borderLeftColor?: string;
    /** Outer focus ring width (purely visual, never triggers Yoga layout). */
    outlineWidth?: number;
    outlineColor?: string;
    /** Distance between the border box and the outline ring (can be negative for inset). */
    outlineOffset?: number;
    opacity?: number | AnimExpr;
    overflow?: "visible" | "hidden";
    boxShadow?: string | BoxShadowObject;
    /** Declarative CSS-like visual transition shorthand, e.g. `"background-color 150ms ease-out"`. Runs natively on the platform frame clock with zero JS/Yoga per frame. */
    transition?: string;
    /** Comma- or space-separated visual properties to transition (`"all" | "none" | "colors" | "backgroundColor" | "borderColor" | "borderRadius" | "opacity" | "outlineColor" | "outlineWidth" | "boxShadow"`). */
    transitionProperty?: string;
    /** Transition duration in milliseconds (or CSS time string like `"150ms"` / `"0.15s"`). */
    transitionDuration?: number | string;
    /** Transition delay in milliseconds (or CSS time string). */
    transitionDelay?: number | string;
    transitionTimingFunction?: "linear" | "ease" | "ease-in" | "ease-out" | "ease-in-out";
    focusable?: boolean;
    /** Controls whether this element intercepts pointer/scroll hit-testing (`"none"` passes through). */
    pointerEvents?: "auto" | "none";
    cursor?: CursorStyle;
    transform?: TransformStyle;
    color?: string;
    fontSize?: number;
    fontWeight?: "normal" | "bold" | 400 | 500 | 600 | 700;
    fontStyle?: "normal" | "italic";
    /** OpenType numeric alignment: `"tabular-nums"` enables fixed-width digits (`tnum=1`). */
    fontVariant?: "normal" | "tabular-nums" | ("tabular-nums")[];
    textDecorationLine?: "none" | "underline" | "line-through" | "underline line-through";
    letterSpacing?: number;
    lineHeight?: number;
    textAlign?: "left" | "center" | "right";
    fontFamily?: string;
  }

  export type StyleProp = Style | false | null | undefined | StyleProp[];

  export interface PointerEvent {
    x: number;
    y: number;
    clientX: number;
    clientY: number;
    button: number;
    buttons: number;
    pointerId: number;
    clickCount: number;
    ctrl: boolean;
    shift: boolean;
    alt: boolean;
    meta: boolean;
    setPointerCapture(): void;
    releasePointerCapture(): void;
    hasPointerCapture(): boolean;
  }

  export interface ContextMenuEvent {
    x: number;
    y: number;
    clientX: number;
    clientY: number;
    ctrl: boolean;
    shift: boolean;
    alt: boolean;
    meta: boolean;
  }

  export interface FileDropEvent {
    paths: string[];
    uris: string[];
    x: number;
    y: number;
  }

  export interface StateStyleProps {
    /** Applied while the pointer is over the element (resolved natively without JS dispatch). */
    hoverStyle?: StyleProp;
    /** Applied while the primary pointer button is pressed on the element. */
    activeStyle?: StyleProp;
    /** Applied while the element has keyboard focus. */
    focusStyle?: StyleProp;
    /** Applied while the element (or any descendant) currently holds keyboard focus. */
    focusWithinStyle?: StyleProp;
    /** Applied while the element holds focus via keyboard navigation (or for focused `<Input>`). */
    focusVisibleStyle?: StyleProp;
    /** Applied while `disabled` is true (wins over hover/active/focus). */
    disabledStyle?: StyleProp;
    /** Blocks press and focus interactions; pairs with `disabledStyle`. */
    disabled?: boolean;
  }

  export interface CommonEvents extends StateStyleProps {
    /** Stable test identifier used by the headless Test Driver (`cppsh/testing`). Zero layout/event cost. */
    testID?: string;
    /** Native delayed tooltip shown on hover (500ms default + 300ms warm scrub grace period). */
    tooltip?: TooltipProp;
    /** Smoothly interpolates descendant frame moves/resizes on the platform frame clock without per-frame Yoga. */
    animateLayout?: AnimateLayoutProp;
    onPress?: () => void;
    onHoverIn?: () => void;
    onHoverOut?: () => void;
    onFocus?: () => void;
    onBlur?: () => void;
    onKeyDown?: (event: KeyEvent) => void;
    onKeyUp?: (event: KeyEvent) => void;
    onPointerDown?: (event: PointerEvent) => void;
    onPointerMove?: (event: PointerEvent) => void;
    onPointerUp?: (event: PointerEvent) => void;
    onContextMenu?: (event: ContextMenuEvent) => void;
    onFileDrop?: (event: FileDropEvent) => void;
    ref?: ElementRef;
  }

  export interface ViewProps extends CommonEvents {
    style?: StyleProp;
    children?: JSX.Children;
  }

  export type EllipsizeMode = "tail" | "middle" | "start" | "clip";

  export interface SelectionChangeEvent {
    text: string;
    /** Union bounding box of the selection in surface/window coordinates (null when empty). */
    bounds: { x: number; y: number; width: number; height: number } | null;
    /** Alias of `bounds` in root surface coordinates. */
    pageBounds: { x: number; y: number; width: number; height: number } | null;
    /** True while a pointer drag is actively extending the selection. */
    dragging: boolean;
  }

  export interface TextProps extends CommonEvents {
    style?: StyleProp;
    numberOfLines?: number;
    ellipsizeMode?: EllipsizeMode;
    selectable?: boolean;
    selectionColor?: string;
    onSelectionChange?: (event: SelectionChangeEvent) => void;
    children?: JSX.Children;
  }

  export interface SelectableProps extends CommonEvents {
    style?: StyleProp;
    enabled?: boolean;
    selectable?: boolean;
    selectionColor?: string;
    onSelectionChange?: (event: SelectionChangeEvent) => void;
    children?: JSX.Children;
  }

  /** Inline run inside <Text>; supports onPress hit-testing and pill backgrounds via backgroundColor + borderRadius + paddingHorizontal. */
  export interface SpanProps extends CommonEvents {
    style?: StyleProp;
    children?: JSX.Children;
  }

  export interface ScrollEvent {
    x: number;
    y: number;
    viewportWidth: number;
    viewportHeight: number;
    contentWidth: number;
    contentHeight: number;
  }

  export interface ScrollProps extends CommonEvents {
    style?: StyleProp;
    horizontal?: boolean;
    showsIndicator?: boolean;
    smoothWheel?: boolean;
    onScroll?: (event: ScrollEvent) => void;
    children?: JSX.Children;
  }

  export interface PasteEvent {
    hasText: boolean;
    hasImage: boolean;
    /** UTF-8 byte length of the clipboard text payload. */
    textLength: number;
    readonly defaultPrevented: boolean;
    preventDefault(): void;
  }

  export interface InputProps extends CommonEvents {
    style?: StyleProp;
    value?: string;
    placeholder?: string;
    placeholderTextColor?: string;
    editable?: boolean;
    secureTextEntry?: boolean;
    multiline?: boolean;
    autoGrow?: boolean;
    maxHeight?: number;
    selectionColor?: string;
    caretColor?: string;
    /** Native Pango inline highlights (e.g. `@file` mentions, `$skill` tags) inside `<Input>`. */
    highlights?: InputHighlight[];
    onChangeText?: (text: string) => void;
    onSelectionChange?: (selection: InputSelection) => void;
    onSubmit?: (text: string) => void;
    onPaste?: (event: PasteEvent) => void;
  }

  export interface FocusScopeProps extends CommonEvents {
    style?: StyleProp;
    /** Traps Tab / Shift+Tab focus cycling inside this subtree while true (default `true`). */
    trapped?: boolean;
    /** Restores focus to the previously focused element when unmounted or untrapped (default `true`). */
    restoreFocus?: boolean;
    /** Automatically focuses the first focusable descendant when activated (default `true`). */
    autoFocus?: boolean;
    children?: JSX.Children;
  }

  export interface ImageProps extends CommonEvents {
    style?: StyleProp;
    source: string | { uri: string };
    resizeMode?: "cover" | "contain" | "stretch" | "center";
    tintColor?: string | null;
  }

  export interface IconProps extends CommonEvents {
    style?: StyleProp;
    source?: string | { uri: string };
    svg?: string;
    size?: number;
    color?: string | null;
    tintColor?: string | null;
    resizeMode?: "contain" | "cover" | "stretch" | "center";
  }

  export type PopoverPlacement =
    | "bottom-start"
    | "bottom"
    | "bottom-end"
    | "top-start"
    | "top"
    | "top-end"
    | "right-start"
    | "right"
    | "right-end"
    | "left-start"
    | "left"
    | "left-end";

  export interface OverlayProps extends CommonEvents {
    style?: StyleProp;
    modal?: boolean;
    dismissOnOutsidePress?: boolean;
    backdropColor?: string;
    /** Anchor element for non-modal popovers (positions, flips, and clamps the content to the viewport). */
    anchor?: ElementHandle | null;
    placement?: PopoverPlacement;
    offset?: number;
    viewportMargin?: number;
    onDismiss?: () => void;
    children?: JSX.Children;
  }

  export interface PopoverProps extends CommonEvents {
    style?: StyleProp;
    anchor?: ElementHandle | null;
    placement?: PopoverPlacement;
    offset?: number;
    viewportMargin?: number;
    dismissOnOutsidePress?: boolean;
    onDismiss?: () => void;
    children?: JSX.Children;
  }

  export interface NativeProps extends CommonEvents {
    component: string;
    props?: Record<string, unknown>;
    style?: StyleProp;
    onNativeEvent?: (event: Record<string, unknown>) => void;
  }

  export interface ClipboardImage {
    data: Uint8Array;
    mimeType: string;
    width: number;
    height: number;
  }

  export type ClipboardImageInput =
    | Uint8Array
    | ArrayBuffer
    | {
        data: Uint8Array | ArrayBuffer;
        mimeType?: string;
        width?: number;
        height?: number;
      };

  export const Clipboard: {
    writeText(text: string): Promise<void>;
    readText(): Promise<string>;
    writeImage(image: ClipboardImageInput): Promise<void>;
    readImage(): Promise<ClipboardImage | null>;
  };

  export const Selection: {
    getText(): string;
    copy(): Promise<string>;
    clear(): void;
  };

  export interface ListProps<T> {
    data: readonly T[];
    itemHeight?: number;
    estimatedItemHeight?: number;
    overscan?: number;
    estimatedViewportHeight?: number;
    stickToBottom?: boolean;
    /** Data indices of section headers that pin to the top of the list viewport with push-up collision. */
    stickyHeaderIndices?: number[];
    showsIndicator?: boolean;
    smoothWheel?: boolean;
    key?: (item: T, index: number) => string | number;
    style?: StyleProp;
    onScroll?: (event: ScrollEvent) => void;
    onKeyDown?: (event: KeyEvent) => void;
    onKeyUp?: (event: KeyEvent) => void;
    onFocus?: () => void;
    onBlur?: () => void;
    ref?: ElementRef;
    renderItem?: (item: () => T, index: () => number) => JSX.Element;
    children?: (item: () => T, index: () => number) => JSX.Element;
  }

  export function View(props: ViewProps): JSX.Element;
  export function Text(props: TextProps): JSX.Element;
  export function Span(props: SpanProps): JSX.Element;
  export function Scroll(props: ScrollProps): JSX.Element;
  export function Input(props: InputProps): JSX.Element;
  export function Image(props: ImageProps): JSX.Element;
  export function Icon(props: IconProps): JSX.Element;
  export function Overlay(props: OverlayProps): JSX.Element;
  /** Non-modal anchored overlay with automatic flipping/clamping and pass-through outside clicks. */
  export function Popover(props: PopoverProps): JSX.Element;
  /** Declarative focus trap & restoration scope (composes cleanly with dialogs, popovers, and panels). */
  export function FocusScope(props: FocusScopeProps): JSX.Element;
  /** Registers declarative keyboard shortcuts bound to the current reactive owner; returns a manual dispose function. */
  export function registerKeymap(bindings: KeymapBinding[]): () => void;
  export function Native(props: NativeProps): JSX.Element;
  export function Selectable(props: SelectableProps): JSX.Element;
  export function List<T>(props: ListProps<T>): JSX.Element;
}

declare module "cppsh/testing" {
  import type { KeyEvent } from "cppsh";

  export interface TestNode {
    id: number;
    tag: string;
    testID?: string;
    text?: string;
    placeholder?: string;
    focused: boolean;
    frame?: { x: number; y: number; width: number; height: number };
    children: TestNode[];
  }

  export interface RenderResult {
    container: TestNode;
    unmount(): void;
  }

  export interface KeyModifiers {
    ctrl?: boolean;
    shift?: boolean;
    alt?: boolean;
    meta?: boolean;
  }

  export interface HttpMockRequest {
    url: string;
    method: string;
    headers: Record<string, string>;
    body: string;
  }

  export interface HttpMockResponse {
    status?: number;
    headers?: Record<string, string>;
    body?: string;
  }

  export interface WsMockHandlers {
    onConnect?(event: { wsId: number; payload: { url: string; protocols: string[] } }): void;
    onSend?(event: { wsId: number; payload: { isBinary: boolean; text: string } }): void;
    onClose?(event: { wsId: number; payload: { code: number; reason: string } }): void;
  }

  export function render(ui: () => JSX.Element, options?: { width?: number; height?: number }): RenderResult;
  export function cleanup(): void;
  export function flush(): void;

  export const screen: {
    getByTestId(testId: string): TestNode;
    queryByTestId(testId: string): TestNode | null;
    getByText(text: string): TestNode;
    queryByText(text: string): TestNode | null;
    getByPlaceholder(placeholder: string): TestNode;
    queryByPlaceholder(placeholder: string): TestNode | null;
    tree(): TestNode;
  };

  export function press(target: TestNode | number): void;
  export function typeText(target: TestNode | number, text: string): void;
  export function keyDown(target: TestNode | number | null, key: string, modifiers?: KeyModifiers): void;
  export function keyUp(target: TestNode | number | null, key: string, modifiers?: KeyModifiers): void;
  export function scroll(target: TestNode | number, dy: number, dx?: number): void;
  export function advanceTime(ms: number): void;
  export function setColorScheme(scheme: "light" | "dark"): void;
  export function setClipboardText(text: string): void;
  export function emitHostEvent(module: string, event: string, payload?: unknown): void;
  export function emitWsEvent(wsId: number, event: { type: "open" } | { type: "message"; data: string } | { type: "close"; code?: number; reason?: string; wasClean?: boolean } | { type: "error"; message: string }): void;
  export function setHttpHandler(handler: (req: HttpMockRequest) => HttpMockResponse): void;
  export function setWsHandler(handlers: WsMockHandlers): void;

  export const mock: {
    module(specifier: string, factory: () => Record<string, unknown>): void;
  };

  export interface Matchers {
    readonly not: Matchers;
    toBe(expected: unknown): void;
    toEqual(expected: unknown): void;
    toBeTruthy(): void;
    toBeFalsy(): void;
    toBeNull(): void;
    toContain(item: unknown): void;
    toBeGreaterThan(expected: number): void;
  }

  export function expect(actual: unknown): Matchers;
  export function test(name: string, fn: () => void | Promise<void>): void;
  export const it: typeof test;
  export function describe(name: string, fn: () => void): void;
  export function beforeEach(fn: () => void | Promise<void>): void;
  export function afterEach(fn: () => void | Promise<void>): void;

  export type { KeyEvent };
}

declare module "cppsh/desktop" {
  import type {
    ContextMenuEvent,
    ElementHandle,
    ElementRef,
    FileDropEvent,
    KeyEvent,
    PointerEvent,
    PopoverPlacement,
  } from "cppsh";

  export type { ElementHandle, FileDropEvent, KeyEvent, PopoverPlacement };

  export interface WindowBounds {
    width: number;
    height: number;
    maximized: boolean;
    fullscreen: boolean;
  }

  export type TitlebarStyle = "default" | "custom" | "hidden";

  export type WindowActionName =
    | "maximize"
    | "unmaximize"
    | "minimize"
    | "fullscreen"
    | "unfullscreen"
    | "requestAttention"
    | "close";

  export interface WindowProps {
    id?: string;
    title?: string;
    width?: number;
    height?: number;
    /** Initial X coordinate (best-effort on X11; ignored on Wayland). */
    x?: number;
    /** Initial Y coordinate (best-effort on X11; ignored on Wayland). */
    y?: number;
    decorated?: boolean;
    resizable?: boolean;
    maximized?: boolean;
    fullscreen?: boolean;
    titlebarStyle?: TitlebarStyle;
    customTitlebar?: boolean;
    titlebarHeight?: number;
    ref?: ElementRef;
    onClose?: () => void;
    onKeyDown?: (event: KeyEvent) => void;
    onKeyUp?: (event: KeyEvent) => void;
    onPointerDown?: (event: PointerEvent) => void;
    onPointerMove?: (event: PointerEvent) => void;
    onPointerUp?: (event: PointerEvent) => void;
    onContextMenu?: (event: ContextMenuEvent) => void;
    onFileDrop?: (event: FileDropEvent) => void;
    onBoundsChange?: (bounds: WindowBounds) => void;
    children?: (() => JSX.Element) | JSX.Children;
  }

  export interface FileDialogFilter {
    name: string;
    extensions?: string[];
    mimeTypes?: string[];
  }

  export interface OpenFileDialogOptions {
    title?: string;
    defaultPath?: string;
    acceptLabel?: string;
    multiple?: boolean;
    filters?: FileDialogFilter[];
  }

  export interface OpenFolderDialogOptions {
    title?: string;
    defaultPath?: string;
    acceptLabel?: string;
    multiple?: boolean;
  }

  export interface SaveFileDialogOptions {
    title?: string;
    defaultPath?: string;
    defaultName?: string;
    acceptLabel?: string;
    filters?: FileDialogFilter[];
  }

  export type NotificationPriority = "low" | "normal" | "high" | "urgent";

  export interface NotificationOptions {
    id?: string;
    title: string;
    body?: string;
    icon?: string;
    priority?: NotificationPriority;
  }

  export type WindowTarget = string | ElementHandle;

  export type MenuItemKind = "item" | "separator" | "submenu";

  export interface MenuItem {
    /** Stable identifier (defaults to `item-<index>`). */
    id?: string;
    label?: string;
    shortcut?: string;
    type?: MenuItemKind;
    checked?: boolean;
    enabled?: boolean;
    submenu?: MenuItem[];
    onSelect?: () => void;
  }

  export interface PopupMenuOptions {
    anchor?: ElementHandle | null;
    /** Viewport coordinates when no anchor element is supplied. */
    x?: number;
    y?: number;
    width?: number;
    height?: number;
    placement?: PopoverPlacement;
    offset?: number;
    items: MenuItem[];
    onClose?: () => void;
  }

  /** Shows a native GtkPopoverMenu with nested submenus and checkable items; returns a menu id. */
  export function popupMenu(options: PopupMenuOptions): number;
  /** Closes a popup menu by id (or all popup menus when omitted). */
  export function closeMenu(menuId?: number): void;

  export function Window(props: WindowProps): JSX.Element;
  export function openFileDialog(options?: OpenFileDialogOptions): Promise<string[] | null>;
  export function openFolderDialog(options?: OpenFolderDialogOptions): Promise<string[] | null>;
  export function saveFileDialog(options?: SaveFileDialogOptions): Promise<string | null>;
  export function openExternal(uri: string): Promise<void>;
  export function notify(options: NotificationOptions | string, body?: string): Promise<void>;
  export function maximizeWindow(target?: WindowTarget): Promise<void>;
  export function unmaximizeWindow(target?: WindowTarget): Promise<void>;
  export function minimizeWindow(target?: WindowTarget): Promise<void>;
  export function fullscreenWindow(target?: WindowTarget): Promise<void>;
  export function unfullscreenWindow(target?: WindowTarget): Promise<void>;
  export function requestAttention(target?: WindowTarget): Promise<void>;
  export function windowAction(action: WindowActionName, target?: WindowTarget): Promise<void>;
}

declare var __CPPSH_TEST__: boolean | undefined;

interface FetchRequestInit {
  method?: string;
  headers?: Record<string, string>;
  body?: string;
  signal?: AbortSignal | null;
}

interface ReadableStreamReadResult<T = Uint8Array> {
  done: boolean;
  value?: T;
}

interface ReadableStreamDefaultReader<T = Uint8Array> {
  read(): Promise<ReadableStreamReadResult<T>>;
  cancel(reason?: unknown): Promise<void>;
  releaseLock(): void;
  readonly closed: Promise<void>;
}

interface FetchBodyStream {
  readonly locked: boolean;
  getReader(): ReadableStreamDefaultReader<Uint8Array>;
  cancel(reason?: unknown): Promise<void>;
  [Symbol.asyncIterator](): AsyncIterableIterator<Uint8Array>;
}

interface FetchResponse {
  readonly ok: boolean;
  readonly status: number;
  readonly statusText: string;
  readonly headers: Record<string, string>;
  readonly bodyUsed: boolean;
  readonly body: FetchBodyStream | null;
  text(): Promise<string>;
  json<T = unknown>(): Promise<T>;
  arrayBuffer(): Promise<ArrayBuffer>;
  bytes(): Promise<Uint8Array>;
}

declare function fetch(
  url: string | URL,
  init?: FetchRequestInit
): Promise<FetchResponse>;

interface WebSocketOptions {
  unixSocketPath?: string;
  protocols?: string | string[];
  headers?: Record<string, string>;
}

interface WebSocketEvent {
  type: "open";
  target: WebSocket;
}

interface WebSocketMessageEvent {
  type: "message";
  data: string | ArrayBuffer | Uint8Array;
  target: WebSocket;
}

interface WebSocketErrorEvent {
  type: "error";
  message: string;
  target: WebSocket;
}

interface WebSocketCloseEvent {
  type: "close";
  code: number;
  reason: string;
  wasClean: boolean;
  target: WebSocket;
}

type WebSocketBinaryType = "arraybuffer" | "uint8array";

interface WebSocketEventMap {
  open: WebSocketEvent;
  message: WebSocketMessageEvent;
  error: WebSocketErrorEvent;
  close: WebSocketCloseEvent;
}

declare class WebSocket {
  static readonly CONNECTING: 0;
  static readonly OPEN: 1;
  static readonly CLOSING: 2;
  static readonly CLOSED: 3;

  readonly CONNECTING: 0;
  readonly OPEN: 1;
  readonly CLOSING: 2;
  readonly CLOSED: 3;

  readonly url: string;
  readonly readyState: 0 | 1 | 2 | 3;
  readonly protocol: string;
  readonly extensions: string;
  readonly bufferedAmount: number;
  binaryType: WebSocketBinaryType;

  onopen: ((event: WebSocketEvent) => void) | null;
  onmessage: ((event: WebSocketMessageEvent) => void) | null;
  onerror: ((event: WebSocketErrorEvent) => void) | null;
  onclose: ((event: WebSocketCloseEvent) => void) | null;

  constructor(
    url: string | URL,
    protocolsOrOptions?: string | string[] | WebSocketOptions,
    options?: WebSocketOptions
  );

  send(data: string | ArrayBuffer | ArrayBufferView): void;
  close(code?: number, reason?: string): void;

  addEventListener<K extends keyof WebSocketEventMap>(
    type: K,
    listener: (event: WebSocketEventMap[K]) => void
  ): void;
  removeEventListener<K extends keyof WebSocketEventMap>(
    type: K,
    listener: (event: WebSocketEventMap[K]) => void
  ): void;
}
declare function setTimeout(fn: () => void, ms?: number): number;
declare function clearTimeout(id: number): void;
declare function setInterval(fn: () => void, ms?: number): number;
declare function clearInterval(id: number): void;
declare function queueMicrotask(callback: () => void): void;

interface DOMException extends Error {
  readonly code: number;
  readonly message: string;
  readonly name: string;
}

declare var DOMException: {
  prototype: DOMException;
  new (message?: string, name?: string): DOMException;
};

interface Crypto {
  randomUUID(): `${string}-${string}-${string}-${string}-${string}`;
}

declare var crypto: Crypto;

interface TextEncoderEncodeIntoResult {
  read: number;
  written: number;
}

interface TextEncoder {
  readonly encoding: string;
  encode(input?: string): Uint8Array;
  encodeInto(source: string, destination: Uint8Array): TextEncoderEncodeIntoResult;
}

declare var TextEncoder: {
  prototype: TextEncoder;
  new (): TextEncoder;
};

interface TextDecoderOptions {
  fatal?: boolean;
  ignoreBOM?: boolean;
}

interface TextDecodeOptions {
  stream?: boolean;
}

interface TextDecoder {
  readonly encoding: string;
  readonly fatal: boolean;
  readonly ignoreBOM: boolean;
  decode(input?: ArrayBufferView | ArrayBuffer, options?: TextDecodeOptions): string;
}

declare var TextDecoder: {
  prototype: TextDecoder;
  new (label?: string, options?: TextDecoderOptions): TextDecoder;
};

interface URLSearchParams {
  readonly size: number;
  append(name: string, value: string): void;
  delete(name: string, value?: string): void;
  get(name: string): string | null;
  getAll(name: string): string[];
  has(name: string, value?: string): boolean;
  set(name: string, value: string): void;
  sort(): void;
  toString(): string;
  forEach(
    callbackfn: (value: string, key: string, parent: URLSearchParams) => void,
    thisArg?: unknown
  ): void;
  entries(): IterableIterator<[string, string]>;
  keys(): IterableIterator<string>;
  values(): IterableIterator<string>;
  [Symbol.iterator](): IterableIterator<[string, string]>;
}

declare var URLSearchParams: {
  prototype: URLSearchParams;
  new (
    init?: string | string[][] | Record<string, string> | URLSearchParams
  ): URLSearchParams;
};

interface URL {
  href: string;
  readonly origin: string;
  protocol: string;
  username: string;
  password: string;
  host: string;
  hostname: string;
  port: string;
  pathname: string;
  search: string;
  readonly searchParams: URLSearchParams;
  hash: string;
  toString(): string;
  toJSON(): string;
}

declare var URL: {
  prototype: URL;
  new (url: string | URL, base?: string | URL): URL;
  canParse(url: string | URL, base?: string | URL): boolean;
  parse(url: string | URL, base?: string | URL): URL | null;
};

interface AbortEvent {
  readonly type: "abort";
  readonly target: AbortSignal;
  readonly currentTarget: AbortSignal;
  readonly bubbles: boolean;
  readonly cancelable: boolean;
  readonly defaultPrevented: boolean;
  stopPropagation(): void;
  preventDefault(): void;
}

type AbortEventListener =
  | ((event: AbortEvent) => void)
  | { handleEvent(event: AbortEvent): void };

interface AbortEventListenerOptions {
  once?: boolean;
}

interface AbortSignal {
  readonly aborted: boolean;
  readonly reason: unknown;
  onabort: ((event: AbortEvent) => void) | null;
  throwIfAborted(): void;
  addEventListener(
    type: "abort",
    listener: AbortEventListener | null,
    options?: AbortEventListenerOptions
  ): void;
  removeEventListener(type: "abort", listener: AbortEventListener | null): void;
}

declare var AbortSignal: {
  prototype: AbortSignal;
  abort(reason?: unknown): AbortSignal;
  timeout(milliseconds: number): AbortSignal;
};

interface AbortController {
  readonly signal: AbortSignal;
  abort(reason?: unknown): void;
}

declare var AbortController: {
  prototype: AbortController;
  new (): AbortController;
};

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
