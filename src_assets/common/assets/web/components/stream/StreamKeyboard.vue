<script setup lang="ts">
/**
 * Opens a touch device's own keyboard for the stream, through a hidden text
 * field, and adds the keys that phone keyboards leave out.
 */
import { onBeforeUnmount, onMounted, reactive, ref, watch } from 'vue';
import { useI18n } from 'vue-i18n';

import { UiIcon } from '@/components/ui';
import type { InputModifiers } from '@/types/webrtc';
import {
  keyPressForCharacter,
  TypedTextTracker,
  type StreamKeyPress,
  type TextEdit,
} from '@/utils/webrtc/textInput';

interface ExtraKey {
  code: string;
  glyph?: string;
  name?: string;
}

type StickyModifier = 'alt' | 'ctrl' | 'shift';

const props = defineProps<{ fullscreen: boolean }>();
const open = defineModel<boolean>('open', { required: true });
const emit = defineEmits<{
  press: [key: StreamKeyPress];
  text: [text: string];
}>();

const { t } = useI18n();

const leadingKeys: ExtraKey[] = [
  { code: 'Escape', name: 'escape' },
  { code: 'Tab', name: 'tab' },
];
const stickyModifiers: StickyModifier[] = ['ctrl', 'alt', 'shift'];
const trailingKeys: ExtraKey[] = [
  { code: 'MetaLeft', name: 'windows' },
  { code: 'ArrowLeft', glyph: '←', name: 'left' },
  { code: 'ArrowUp', glyph: '↑', name: 'up' },
  { code: 'ArrowDown', glyph: '↓', name: 'down' },
  { code: 'ArrowRight', glyph: '→', name: 'right' },
  { code: 'Delete', name: 'delete' },
  { code: 'Home', name: 'home' },
  { code: 'End', name: 'end' },
  { code: 'PageUp', name: 'page_up' },
  { code: 'PageDown', name: 'page_down' },
  ...Array.from({ length: 12 }, (_value, index) => ({ code: `F${index + 1}` })),
];
const extraKeyCodes = new Set([...leadingKeys, ...trailingKeys].map((key) => key.code));

const field = ref<HTMLTextAreaElement | null>(null);
const keys = ref<HTMLElement | null>(null);
const keyboardInset = ref(0);
const sticky = reactive<Record<StickyModifier, boolean>>({ alt: false, ctrl: false, shift: false });
const typedText = new TypedTextTracker();

function keyName(key: ExtraKey): string {
  return key.name ? t(`ui.browser_stream.keyboard.keys.${key.name}`) : key.code;
}

function heldModifiers(event?: KeyboardEvent): InputModifiers {
  return {
    alt: sticky.alt || event?.altKey === true,
    ctrl: sticky.ctrl || event?.ctrlKey === true,
    meta: false,
    shift: sticky.shift || event?.shiftKey === true,
  };
}

function releaseStickyModifiers(): void {
  for (const modifier of stickyModifiers) sticky[modifier] = false;
}

/** Forgets the current word, because the host's cursor may be somewhere else now. */
function startNewText(): void {
  const element = field.value;
  if (!element) return;
  element.value = typedText.reset();
  if (document.activeElement === element) {
    element.setSelectionRange(element.value.length, element.value.length);
  }
}

function press(key: StreamKeyPress): void {
  emit('press', key);
  releaseStickyModifiers();
  startNewText();
}

function pressExtraKey(key: ExtraKey): void {
  press({ code: key.code, key: key.code, modifiers: heldModifiers() });
}

/** Ctrl+C and similar need a real key, because typed text cannot carry a modifier. */
function shortcutFor(edit: TextEdit): StreamKeyPress | null {
  const modifiers = heldModifiers();
  if (!modifiers.alt && !modifiers.ctrl && !modifiers.shift) return null;
  if (edit.backspaces === 1 && !edit.text) {
    return { code: 'Backspace', key: 'Backspace', modifiers };
  }
  return edit.backspaces === 0 ? keyPressForCharacter(edit.text, modifiers) : null;
}

function onInput(event: Event): void {
  const edit = typedText.update((event.target as HTMLTextAreaElement).value);
  const shortcut = shortcutFor(edit);
  if (shortcut) {
    press(shortcut);
    return;
  }
  for (let count = 0; count < edit.backspaces; count += 1) {
    emit('press', { code: 'Backspace', key: 'Backspace', modifiers: heldModifiers() });
  }
  if (edit.text) emit('text', edit.text);
  if (edit.text || edit.backspaces) releaseStickyModifiers();
  if (!(event as InputEvent).isComposing) onWordFinished();
}

/** Changing the field while a word is being composed would cancel that word. */
function onWordFinished(): void {
  if (typedText.stale) startNewText();
}

/**
 * Handles the keys that change no text. Characters, Enter, and Backspace are
 * left to the text field, which works with every keyboard and language.
 */
function onKeydown(event: KeyboardEvent): void {
  if (event.isComposing) return;
  const modifiers = heldModifiers(event);
  let key: StreamKeyPress | null = null;
  if (extraKeyCodes.has(event.key)) {
    key = { code: event.key, key: event.key, modifiers };
  } else if (event.ctrlKey && !event.altKey) {
    key = keyPressForCharacter(event.key, modifiers);
  }
  if (!key) return;
  event.preventDefault();
  press(key);
}

function onFocus(): void {
  open.value = true;
  startNewText();
}

function onFocusOut(event: FocusEvent): void {
  const next = event.relatedTarget as Node | null;
  if (next && (next === field.value || keys.value?.contains(next))) return;
  open.value = false;
}

/** Keeps the keys and the video above the device's keyboard, which covers a fullscreen page. */
function updateKeyboardInset(): void {
  const viewport = window.visualViewport;
  const surface = keys.value?.parentElement;
  if (!open.value || !props.fullscreen || !viewport || !surface) {
    keyboardInset.value = 0;
    return;
  }
  const visibleBottom = viewport.offsetTop + viewport.height;
  keyboardInset.value = Math.max(
    0,
    Math.round(surface.getBoundingClientRect().bottom - visibleBottom),
  );
}

/** Call this directly from a tap: browsers show their keyboard only for a user's own action. */
function show(): void {
  // A keyboard that was dismissed can leave the field focused. Only a new focus reopens it.
  field.value?.blur();
  field.value?.focus({ preventScroll: props.fullscreen });
}

function hide(): void {
  open.value = false;
}

watch(open, (isOpen) => {
  if (isOpen) return;
  releaseStickyModifiers();
  field.value?.blur();
});
watch([open, () => props.fullscreen], updateKeyboardInset, { flush: 'post' });

onMounted(() => {
  startNewText();
  window.visualViewport?.addEventListener('resize', updateKeyboardInset);
  window.visualViewport?.addEventListener('scroll', updateKeyboardInset);
});
onBeforeUnmount(() => {
  window.visualViewport?.removeEventListener('resize', updateKeyboardInset);
  window.visualViewport?.removeEventListener('scroll', updateKeyboardInset);
});

defineExpose({ show, startNewText });
</script>

<template>
  <textarea
    ref="field"
    class="stream-keyboard__field"
    :class="{ 'stream-keyboard__field--fullscreen': fullscreen }"
    :aria-label="t('ui.browser_stream.keyboard.field')"
    autocapitalize="off"
    autocomplete="off"
    autocorrect="off"
    rows="1"
    spellcheck="false"
    tabindex="-1"
    @blur="onFocusOut"
    @compositionend="onWordFinished"
    @focus="onFocus"
    @input="onInput"
    @keydown.stop="onKeydown"
    @keyup.stop
  />
  <div
    v-show="open"
    ref="keys"
    class="stream-keyboard"
    role="group"
    :aria-label="t('ui.browser_stream.keyboard.extra_keys')"
    :style="{ marginBlockEnd: `${keyboardInset}px` }"
    @click.stop
    @focusout="onFocusOut"
    @keydown.stop
    @keyup.stop
    @mousedown.prevent.stop
    @pointercancel.stop
    @pointerdown.stop
    @pointermove.stop
    @pointerup.stop
    @wheel.stop
  >
    <div class="stream-keyboard__keys">
      <button
        v-for="key in leadingKeys"
        :key="key.code"
        class="stream-keyboard__key"
        type="button"
        @click="pressExtraKey(key)"
      >
        {{ keyName(key) }}
      </button>
      <button
        v-for="modifier in stickyModifiers"
        :key="modifier"
        class="stream-keyboard__key"
        type="button"
        :aria-pressed="sticky[modifier]"
        @click="sticky[modifier] = !sticky[modifier]"
      >
        {{ t(`ui.browser_stream.keyboard.keys.${modifier}`) }}
      </button>
      <button
        v-for="key in trailingKeys"
        :key="key.code"
        class="stream-keyboard__key"
        type="button"
        :aria-label="key.glyph ? keyName(key) : undefined"
        @click="pressExtraKey(key)"
      >
        {{ key.glyph ?? keyName(key) }}
      </button>
    </div>
    <button
      class="stream-keyboard__key"
      type="button"
      :aria-label="t('ui.browser_stream.keyboard.hide')"
      @click="hide"
    >
      <UiIcon name="chevron-down" :size="18" />
    </button>
  </div>
</template>

<style scoped>
/*
 * The browser scrolls or pans to show the focused field. Next to the keys, that
 * brings the keys into view. In fullscreen the field sits at the top, so that
 * the browser has no reason to push the video off the screen.
 */
.stream-keyboard__field {
  position: absolute;
  inset-block: auto 0;
  inset-inline-start: 0;
  inline-size: 1px;
  block-size: 1px;
  min-block-size: 0;
  padding: 0;
  overflow: hidden;
  border: 0;
  outline: none;
  resize: none;
  opacity: 0;
  pointer-events: none;
  /* Safari zooms the page when a focused field has smaller text. */
  font-size: 16px;
}

.stream-keyboard__field--fullscreen {
  inset-block: 0 auto;
}

.stream-keyboard {
  display: flex;
  inline-size: 100%;
  min-inline-size: 0;
  align-items: center;
  gap: var(--vs-space-4);
  padding: var(--vs-space-4);
  border-block-start: 1px solid rgb(255 255 255 / 0.16);
  background: rgb(10 12 18);
  cursor: default;
}

.stream-keyboard__keys {
  display: flex;
  min-inline-size: 0;
  flex: 1;
  gap: var(--vs-space-4);
  overflow-x: auto;
  /* Room for the focus ring, which the scrolling row would otherwise cut off. */
  padding: var(--vs-space-4);
  overscroll-behavior-x: contain;
  scrollbar-width: none;
  touch-action: pan-x;
}

.stream-keyboard__key {
  display: inline-grid;
  min-inline-size: var(--vs-size-control-touch);
  min-block-size: var(--vs-size-control-touch);
  flex: none;
  place-items: center;
  padding-inline: var(--vs-space-8);
  border: 1px solid rgb(255 255 255 / 0.18);
  border-radius: var(--vs-radius-control);
  background: rgb(255 255 255 / 0.08);
  color: rgb(255 255 255 / 0.9);
  cursor: pointer;
  font: inherit;
  font-size: var(--vs-type-size-control);
  touch-action: pan-x;
  user-select: none;
}

.stream-keyboard__key:active {
  background: rgb(255 255 255 / 0.2);
}

.stream-keyboard__key[aria-pressed='true'] {
  border-color: rgb(255 255 255);
  background: rgb(255 255 255 / 0.9);
  color: rgb(10 12 18);
}
</style>
