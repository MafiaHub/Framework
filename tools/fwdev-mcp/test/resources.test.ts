import { describe, expect, it } from "vitest";
import { hasRequired, INSTANCES_URI, parameterNames, parseUri, resourceTemplate, resourceUri, typedParams } from "../src/resources.js";

const schema = { type: "object", properties: { entity: { type: "integer" }, component: { type: "string" }, any: {} }, required: ["entity"] };

describe("resource URIs", () => {
    it("encodes the alias", () => {
        expect(resourceUri("server", "tick.stats")).toBe("fwdev://server/tick.stats");
        expect(resourceUri("my server", "tick.stats")).toBe("fwdev://my%20server/tick.stats");
        expect(resourceUri("a/b", "ecs.get")).toBe("fwdev://a%2Fb/ecs.get");
        expect(resourceUri("x?y", "tick.stats")).toBe("fwdev://x%3Fy/tick.stats");
    });

    it("parses back what it wrote", () => {
        expect(parseUri("fwdev://my%20server/tick.stats")).toEqual({ alias: "my server", command: "tick.stats", query: {} });
        expect(parseUri(`${resourceUri("a/b", "ecs.get")}?entity=5&component=x.Y`)).toEqual({ alias: "a/b", command: "ecs.get", query: { entity: "5", component: "x.Y" } });
        expect(parseUri(resourceUri("x?y", "tick.stats"))?.alias).toBe("x?y");
        for (const alias of ["server", "my server", "a/b", "x?y", "a#b", "a&b=c", "50%", "a:b@c", "{x}", "Ünïcode ✓", "a,b", "UPPER"]) {
            expect(parseUri(resourceUri(alias, "tick.stats")), alias).toEqual({ alias, command: "tick.stats", query: {} });
        }
    });

    it("decodes query values", () => {
        expect(parseUri("fwdev://server/ecs.query?expr=a.B%2C%20c.D&limit=5")?.query).toEqual({ expr: "a.B, c.D", limit: "5" });
        expect(parseUri("fwdev://server/x?value=%7B%22a%22%3A%5B1%2C2%5D%7D")?.query).toEqual({ value: '{"a":[1,2]}' });
        // As a form is decoded (URLSearchParams): `+` is a space and `%2B` a plus, the last of a repeated name is kept, a name without `=` has
        // the empty value, and an escape that is not UTF-8 becomes U+FFFD instead of failing the read.
        expect(parseUri("fwdev://server/x?expr=a+b%2Bc")?.query).toEqual({ expr: "a b+c" });
        expect(parseUri("fwdev://server/x?limit=1&limit=2")?.query).toEqual({ limit: "2" });
        expect(parseUri("fwdev://server/x?flag&other=")?.query).toEqual({ flag: "", other: "" });
        expect(parseUri("fwdev://server/x?value=%FF")?.query).toEqual({ value: "\ufffd" });
        expect(parseUri("fwdev://server/x?limit=5#part")?.query).toEqual({ limit: "5" });
    });

    it("refuses what is not one of ours", () => {
        expect(parseUri("https://example.com/x")).toBeUndefined();
        expect(parseUri("not a uri")).toBeUndefined();
        expect(parseUri(INSTANCES_URI)).toBeUndefined(); // no command: the gateway answers it by its own name
        expect(parseUri("fwdev://server")).toBeUndefined();
        expect(parseUri("fwdev://server/")).toBeUndefined();
        expect(parseUri("fwdev://server/a/b")).toBeUndefined();
        expect(parseUri("fwdev:///tick.stats")).toBeUndefined();
        expect(parseUri("fwdev://server%E0%A4%A/tick.stats")).toBeUndefined(); // a broken escape
    });

    it("writes a template with the parameter names", () => {
        expect(resourceTemplate("server", "ecs.get", ["entity", "component"])).toBe("fwdev://server/ecs.get{?entity,component}");
        expect(resourceTemplate("my server", "echo", ["msg"])).toBe("fwdev://my%20server/echo{?msg}");
    });
});

describe("resource parameters", () => {
    it("reads the names and whether one is required", () => {
        expect(parameterNames(schema)).toEqual(["entity", "component", "any"]);
        expect(hasRequired(schema)).toBe(true);
        expect(parameterNames({ type: "object" })).toEqual([]);
        // ecs.get's schema: `entity` is an id or a name, required and not declared. A template without it could not be read.
        expect(parameterNames({ type: "object", properties: { component: { type: "string" } }, required: ["entity", "component"] })).toEqual(["component", "entity"]);
        expect(parameterNames({ type: "object", required: ["id", 5, "id"] })).toEqual(["id"]);
        expect(hasRequired({ type: "object", properties: { msg: { type: "string" } } })).toBe(false);
        expect(hasRequired({ type: "object", required: [] })).toBe(false);
        for (const none of [undefined, null, "object", 5, []]) {
            expect(parameterNames(none)).toEqual([]);
            expect(hasRequired(none)).toBe(false);
        }
    });

    it("types query values by the schema", () => {
        expect(typedParams(schema, { entity: "5", component: "5", any: "true" })).toEqual({ entity: 5, component: "5", any: true });
        expect(typedParams(schema, { any: "hello" })).toEqual({ any: "hello" });
        expect(typedParams(schema, {})).toEqual({});
        const rich = { type: "object", properties: { at: { type: "array" }, on: { type: "boolean" }, either: { type: ["integer", "string"] }, mode: { enum: ["a", "b"] } } };
        expect(typedParams(rich, { at: "[1,2,3]", on: "false", either: "7", mode: "a" })).toEqual({ at: [1, 2, 3], on: false, either: 7, mode: "a" });
        expect(typedParams(rich, { undeclared: "12", other: "x y" })).toEqual({ undeclared: 12, other: "x y" });
        expect(typedParams(undefined, { a: "1" })).toEqual({ a: 1 });
    });

    it("refuses text that is not JSON for a type other than string", () => {
        expect(() => typedParams(schema, { entity: "five" })).toThrow(/entity/);
        expect(() => typedParams({ type: "object", properties: { on: { type: "boolean" } } }, { on: "" })).toThrow(/on/);
    });
});
