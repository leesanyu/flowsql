export interface ExplorationHandoff {
  context_revision: string;
  source: {
    source_id: string;
    schema_revision: string;
    kind: 'database' | 'dataframe';
    access_locator: Record<string, string>;
    fields: Array<{ field_id: string; label: string; type: string }>;
  };
  workflow: { workflow: unknown[]; limit?: number };
  chart: unknown;
  selection?: { filters: unknown[]; label: string };
  snapshot_id?: string;
  result_ref?: string;
  evidence_id?: string;
}
export interface WorkspaceConfiguration {
  data_url: string;
  agent_url: string;
  exploration_url: string;
  trusted_origins: string[];
}
export interface WorkspaceState {
  session_id: string | null;
  snapshot: unknown;
  event_cursor: number;
  generation: number;
  selection: unknown;
  draft: unknown;
  pending_request: { path: string; body: unknown } | null;
}
// Messages travel only between the configured origin and the known iframe/opener.
export type WorkspaceMessage =
  | { type: 'diagnosis-ready' }
  | { type: 'diagnosis-handoff'; payload: ExplorationHandoff }
  | { type: 'diagnosis-session'; payload: { session_id: string } }
  | { type: 'diagnosis-return'; payload: { session_id: string | null } };

export interface EvidenceComputeRequest { evidence_id: string; query: {workflow: unknown[]; limit?: number; offset?: number} }
export interface SelectionBindingRequest { selection_id: string }
export interface SelectionBinding { source_ref: unknown; filters: unknown[]; selection_id: string; evidence_id: string; report_id: string }
export interface ReportEdit {
  base: {report_id: string; revision: number; title: string; context: Record<string, unknown>; blocks: unknown[]; findings: unknown[]; evidence_ids: string[]};
  title: string;
  conclusion: string;
  blocks: Array<{key: string; selected: boolean; block: unknown}>;
  sources: Array<{report_id: string; revision: number}>;
  findings: unknown[];
  evidence_ids: string[];
  pending: {request_id: string; report_id?: string; expected_revision: number; report: unknown} | null;
}
