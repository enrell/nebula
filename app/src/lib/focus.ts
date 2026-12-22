/** `use:` it on the field a person types in next. The autofocus attribute does nothing while another field has the focus. */
export function focusHere(el: HTMLElement) {
  queueMicrotask(() => el.isConnected && el.focus());
}
