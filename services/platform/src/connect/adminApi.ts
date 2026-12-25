// COPIED VERBATIM from CoreVideo-Connect services/connect/src/adminApi.ts at commit
// 848987221aa1d30ab9c4d78ab4dd436682499822 ("Add crew C1: invited crew members and carry-over (Connect)", #34). Re-copy it
// from Connect; never edit below this header.

// The ConnectAdmin RPC contract (plan "Shared interfaces"). Manage (cvp-platform-core
// services/platform/src/connect/adminApi.ts) holds a verbatim copy of this file with a header naming
// the source commit: re-copy it, never edit the copy. Self-contained on purpose: it imports nothing,
// so the copy compiles in Manage. The mirrors of the connect-proto v2 types below carry the same
// field names and types as web/src/protocol/ (test/rpc.test.ts admin_api_mirrors_proto_types
// asserts they stay assignable both ways).

// ---- connect-proto v2 mirrors ----

export type Channel = { id: number; name: string; color: string };
export type Assign = { channel: number; talk: boolean; listen: boolean; level_db: number; pan: number };
export type Feed = { id: number; name: string; color: string; publisher: string };
export type Ifb = { id: number; name: string; talent: string };
export type FeedAssign = { feed: number; level_db: number; pan: number };
export type MemberConfig = {
  id: string;
  kind: "person" | "guest_link";
  person: string | null;
  name: string;
  assigns: Assign[];
  role: string | null;
  feeds: FeedAssign[];
  ifb_talk: number[];
  controller: boolean;
  all_talk: boolean;
  tally_pin: number | null;
};

// ---- caller context and the platform show ----

export type CrewRole = "td" | "a1" | "a2" | "gfx" | "producer";
/** Who is calling, as Manage authenticated them. Connect re-checks it on every call. */
export type Caller = {
  person_id: string;
  org_id: string;
  org_role: "owner" | "admin" | "member";
  platform_roles: string[];
  acting: boolean;
};
/** The platform show, read by Manage on this call. Connect stores name, slug and archived from it. */
export type PlatformShow = { id: string; org_id: string; name: string; slug: string; archived: boolean };
/** The show's crew: active org members with the `connect` product whose allow-list permits the show. */
export type CrewMember = {
  person_id: string;
  name: string;
  crew_role: CrewRole | null;
  /** The org invite this person accepted (the newest, if several); absent = null. */
  from_invite?: string | null;
};
/** An open org invite that would make its holder crew of the show. */
export type CrewInvite = {
  invite_id: string;
  name: string;
  /** The invite's email, lower-cased and trimmed by Manage (the park/restore key); null when the invite has none. */
  email: string | null;
  crew_role: CrewRole | null;
};
/** One crew list entry: a person, or an open invite (shown as an Invited row). */
export type CrewEntry = CrewMember | CrewInvite;

// ---- show model ----

export type RoleId = "producer" | "director" | "td" | "camera" | "talent" | "a1" | "stage";
export type RoleTemplate = {
  id: RoleId;
  assigns: Assign[];
  /** "all": every feed of the show (now and added later) at 0 dB, centre. */
  feeds: "all" | FeedAssign[];
  /** "all": every IFB of the show (now and added later). */
  ifbs: "all" | number[];
  controller: boolean;
  all_talk: boolean;
};
export type MemberSettings = {
  member: string;
  role: RoleId | null;
  overrides: {
    /** Replaces the role's assign on that channel; talk = listen = false removes it. */
    assigns: Assign[];
    /** Adds the feed, or replaces the role's level and pan for it. */
    feeds: FeedAssign[];
    /** allow true adds the IFB, false removes the role's. */
    ifbs: { ifb: number; allow: boolean }[];
    /** null: the role's. */
    controller: boolean | null;
    all_talk: boolean | null;
  };
  tally_pin: number | null;
};
export type ShowSettings = { region: string; guest_slots: number; starts_at: number | null; ends_at: number | null; ifb_duck_db: number };
export type AdminShow = {
  enabled: boolean;
  version: number;
  settings: ShowSettings;
  channels: Channel[];
  roles: RoleTemplate[];
  /**
   * invite: the i_ invite id (invited rows; a person row carried over from an invite keeps it as
   * provenance; null otherwise). restored_at: Unix s, invited rows restored from parked settings.
   * For an invited row, `effective` is the config they would get as a person: kind "person", person: null.
   */
  members: (MemberSettings & {
    kind: "person" | "guest_link" | "invited";
    person: string | null;
    invite: string | null;
    restored_at: number | null;
    name: string;
    effective: MemberConfig;
  })[];
  /** Every stored member row, gone included (the crew_too_large count). */
  members_total: number;
  feeds: Feed[];
  ifbs: Ifb[];
  links: { id: string; member: string; expires_at: number; max_uses: number; uses: number; revoked: boolean }[];
  live: { state: "idle" | "starting" | "ready" | "at_capacity"; sessions: number };
};

// ---- servers (platform admin) ----

export type NodeView = {
  id: string;
  region: string;
  name: string;
  instance_id: string | null;
  state: string;
  state_since: number;
  keep_on: boolean;
  flag: string | null;
  public_ip: string | null;
  shows: { show: string; reserved: number; sessions: number }[];
  unplaced_sessions: { show: string; sessions: number }[];
  slots: { used: number; place_limit: number; cap: number };
  health: { last_report_age_s: number | null; overruns_per_min: number | null; cpu: number | null };
  hours_month: number;
  cost_month_usd: number | null;
};
export type FleetSettings = { max_nodes: number; capacity: number | null; spare_per_region: number };
export type ServersView = {
  settings: FleetSettings;
  nodes_counted: number;
  nodes: NodeView[];
  alerts: { region: string; kind: string; at: number; detail: string }[];
};
export type NodeAction = "start" | "stop" | "keep_on" | "keep_off" | "forget";

export type RpcResult<T> = { ok: true; value: T } | { ok: false; status: 400 | 403 | 404 | 409 | 503; error: string };

/**
 * The ConnectAdmin entrypoint (services/connect/src/rpc.ts). Every org method first checks the
 * caller: caller.org_id === show.org_id and org_role owner or admin, else exactly
 * {ok: false, status: 403, error: "forbidden"}. A stored show of another org (a show never changes
 * org) answers like an unknown show: getShow the disabled view, other methods 404 "not_enabled",
 * enableShow 409 "conflict" (also the answer when this org already enabled it). Then the show
 * (name, slug, archived) and the crew are reconciled; a crew that would take the show past 100
 * members answers 409 "crew_too_large" (getShow and removeGuest still run on the stored show). The
 * server methods need caller.platform_roles to include "platform_admin" (else the same 403).
 */
export interface ConnectAdminApi {
  getShow(c: Caller, show: PlatformShow, crew: CrewEntry[]): Promise<RpcResult<AdminShow>>;
  enableShow(c: Caller, show: PlatformShow, crew: CrewEntry[], s: ShowSettings): Promise<RpcResult<AdminShow>>;
  putSettings(c: Caller, show: PlatformShow, crew: CrewEntry[], s: ShowSettings): Promise<RpcResult<AdminShow>>;
  putChannels(c: Caller, show: PlatformShow, crew: CrewEntry[], channels: Channel[]): Promise<RpcResult<AdminShow>>;
  putRole(c: Caller, show: PlatformShow, crew: CrewEntry[], role: RoleTemplate): Promise<RpcResult<AdminShow>>;
  putMember(c: Caller, show: PlatformShow, crew: CrewEntry[], m: MemberSettings): Promise<RpcResult<AdminShow>>;
  addGuest(c: Caller, show: PlatformShow, crew: CrewEntry[], g: { name: string; role: RoleId | null }): Promise<RpcResult<AdminShow>>;
  removeGuest(c: Caller, show: PlatformShow, crew: CrewEntry[], member: string): Promise<RpcResult<AdminShow>>;
  putFeeds(c: Caller, show: PlatformShow, crew: CrewEntry[], feeds: Feed[]): Promise<RpcResult<AdminShow>>;
  putIfbs(c: Caller, show: PlatformShow, crew: CrewEntry[], ifbs: Ifb[]): Promise<RpcResult<AdminShow>>;
  createLink(c: Caller, show: PlatformShow, crew: CrewEntry[], l: { member: string; expires_at: number; max_uses: number }): Promise<RpcResult<{ id: string; url: string }>>;
  revokeLink(c: Caller, show: PlatformShow, crew: CrewEntry[], link: string): Promise<RpcResult<AdminShow>>;
  startShow(c: Caller, show: PlatformShow, crew: CrewEntry[]): Promise<RpcResult<AdminShow>>;
  syncCrew(c: Caller, show: PlatformShow, crew: CrewEntry[]): Promise<RpcResult<null>>;
  listNodes(c: Caller): Promise<RpcResult<ServersView>>;
  nodeAction(c: Caller, node: string, action: NodeAction): Promise<RpcResult<{ state?: string; keep_on?: boolean }>>;
  putFleetSettings(c: Caller, s: { max_nodes?: number; capacity?: number; spare_per_region?: number }): Promise<RpcResult<FleetSettings>>;
}
