import { UriTemplate } from "@modelcontextprotocol/sdk/shared/uriTemplate.js";

export const INSTANCES_URI = "fwdev://instances";

/** The form of a command's resource. Expanding it percent-encodes each value with `encodeURIComponent`; matching it gives them back still encoded. */
const COMMAND_URI = new UriTemplate("fwdev://{alias}/{command}");

function properties(paramsSchema: unknown): Record<string, unknown> {
    const props = (paramsSchema as { properties?: unknown } | null | undefined)?.properties;
    return props !== null && typeof props === "object" && !Array.isArray(props) ? (props as Record<string, unknown>) : {};
}

function required(paramsSchema: unknown): string[] {
    const names = (paramsSchema as { required?: unknown } | null | undefined)?.required;
    return Array.isArray(names) ? names.filter((name): name is string => typeof name === "string") : [];
}

/** `fwdev://<encoded alias>/<command>`. */
export function resourceUri(alias: string, command: string): string {
    return COMMAND_URI.expand({ alias, command });
}

/** The schema's property names, in order, then the names it requires without declaring them (`ecs.get` does that for `entity`); [] when it has none. */
export function parameterNames(paramsSchema: unknown): string[] {
    return [...new Set([...Object.keys(properties(paramsSchema)), ...required(paramsSchema)])];
}

/** True when the schema lists at least one name in `required`. */
export function hasRequired(paramsSchema: unknown): boolean {
    return required(paramsSchema).length > 0;
}

/** `fwdev://<encoded alias>/<command>{?a,b}`. */
export function resourceTemplate(alias: string, command: string, names: string[]): string {
    return `${resourceUri(alias, command)}{?${names.join(",")}}`;
}

/** The alias, command and raw query values of a URI; undefined when it is not one of ours. */
export function parseUri(uri: string): { alias: string; command: string; query: Record<string, string> } | undefined {
    try {
        const url = new URL(uri);
        const query = Object.fromEntries(url.searchParams);
        url.search = "";
        url.hash = "";
        const match = COMMAND_URI.match(url.href);
        if (!match) {
            return undefined;
        }
        return { alias: decodeURIComponent(String(match.alias)), command: decodeURIComponent(String(match.command)), query };
    } catch {
        return undefined; // not a URL, or a broken percent escape
    }
}

/** A `string` property is taken as written; any other declared type is parsed as JSON; a property with no single type is parsed as JSON when that succeeds, else taken as written. Throws on text that is not JSON for a non-string type. */
export function typedParams(paramsSchema: unknown, query: Record<string, string>): Record<string, unknown> {
    const props = properties(paramsSchema);
    const typed = ([name, raw]: [string, string]): [string, unknown] => {
        const type = Object.hasOwn(props, name) ? (props[name] as { type?: unknown } | null)?.type : undefined;
        if (type === "string") {
            return [name, raw];
        }
        try {
            return [name, JSON.parse(raw)];
        } catch {
            if (typeof type === "string") {
                throw new Error(`parameter ${name}: ${JSON.stringify(raw)} is not JSON for the type ${type}`);
            }
            return [name, raw];
        }
    };
    return Object.fromEntries(Object.entries(query).map(typed));
}
