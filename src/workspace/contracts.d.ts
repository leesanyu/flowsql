export interface ExplorationHandoff {
  context_revision: string;
  source: {
    source_id: string;
    schema_revision: string;
    kind: "database" | "dataframe";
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
  exploration_url: string;
  trusted_origins: string[];
}
export interface WorkspaceBootstrap {
  auth_state: "authenticated" | "login_required" | "setup_required";
  principal?: { id: string; display_name: string };
  domains: Array<{
    domain_id: string;
    label: string;
    catalog_revision: string;
  }>;
  capabilities: string[];
  services: {
    data?: {
      state: "ready" | "unavailable" | "unauthorized";
      source_count?: number;
      code?: string;
    };
    agent?: { state: "ready" | "unavailable" | "unauthorized"; code?: string };
  };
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
  | { type: "diagnosis-ready" }
  | { type: "diagnosis-theme"; payload: { theme: "light" | "dark" } }
  | { type: "diagnosis-handoff"; payload: ExplorationHandoff }
  | { type: "diagnosis-session"; payload: { session_id: string } }
  | { type: "diagnosis-return"; payload: { session_id: string | null } };

export interface EvidenceComputeRequest {
  evidence_id: string;
  query: { workflow: unknown[]; limit?: number; offset?: number };
}
export interface SelectionBindingRequest {
  selection_id: string;
}
export interface SelectionBinding {
  selection_id: string;
  evidence_id: string;
  report_id?: string;
}
export interface DirectEvidenceSelection {
  request_id: string;
  evidence_id: string;
  rows: number[];
  fields?: string[];
}
export interface ReportEdit {
  base: {
    report_id: string;
    revision: number;
    title: string;
    context: Record<string, unknown>;
    blocks: unknown[];
    findings: unknown[];
    evidence_ids: string[];
  };
  title: string;
  conclusion: string;
  blocks: Array<{ key: string; selected: boolean; block: unknown }>;
  sources: Array<{ report_id: string; revision: number }>;
  findings: unknown[];
  evidence_ids: string[];
  pending: {
    request_id: string;
    report_id?: string;
    expected_revision: number;
    report: unknown;
  } | null;
}

export interface InvestigationActivity {
  activity_id: string;
  run_id: string;
  sequence: number;
  kind:
    "plan" | "skill" | "tool" | "evidence" | "finding" | "question" | "control";
  status:
    "queued" | "running" | "completed" | "failed" | "cancelled" | "interrupted";
  title: string;
  purpose: string;
  started_at: string;
  updated_at: string;
  ended_at: string | null;
  duration_ms: number | null;
  context_revision: number;
  references: Array<{ kind: string; id: string }>;
  details: Record<string, unknown>;
}

export interface ReportSummary {
  report_id: string;
  revision: number;
  bytes: number;
  title: string;
  saved_at_ms: number;
}
export interface ReportPage {
  items: ReportSummary[];
  offset: number;
  has_more: boolean;
}

export interface InvestigationDraft {
  draft: string;
  selected: SelectionBinding | null;
  context: Record<string, unknown> | null;
  scopeEdited: boolean;
  pending: {
    path: string;
    body: { request_id: string; text: string };
    inputText: string | null;
    contextDraft: unknown;
  } | null;
  control: { sid: string; action: string; body: { request_id: string } } | null;
}
