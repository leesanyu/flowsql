export class InvestigationDrafts {
  constructor(storage, principal) {
    this.storage = storage;
    this.prefix = `diagnosis:${encodeURIComponent(principal)}:investigation:`;
  }
  key(session) {
    return this.prefix + (session || "new");
  }
  read(session) {
    return (
      JSON.parse(this.storage.getItem(this.key(session)) || "null") || {
        draft: "",
        selected: null,
        context: null,
        scopeEdited: false,
        pending: null,
        control: null,
      }
    );
  }
  update(session, patch) {
    const state = { ...this.read(session), ...structuredClone(patch) };
    this.storage.setItem(this.key(session), JSON.stringify(state));
    return state;
  }
  acknowledge(session, request, savedId) {
    const state = this.read(session);
    if (state.pending?.body.request_id !== request.body.request_id) return null;
    state.pending = null;
    if (state.draft === request.inputText) state.draft = "";
    if (JSON.stringify(state.context) === JSON.stringify(request.contextDraft))
      state.scopeEdited = false;
    this.update(savedId, state);
    if (session === null) this.storage.removeItem(this.key(null));
    return state;
  }
}
