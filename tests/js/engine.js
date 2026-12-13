let fails = 0, passes = 0;
function eq(got, want, what) {
  const g = typeof got === "string" ? got : JSON.stringify(got);
  const w = typeof want === "string" ? want : JSON.stringify(want);
  if (g !== w) { fails++; console.log("FAIL " + what + ": got " + g + " want " + w); } else passes++;
}
// numbers
eq(0.1 + 0.2 > 0.29 && 0.1 + 0.2 < 0.31, true, "float add");
eq(String(7 / 2), "3.5", "div");
eq(String(10 / 3), "3.333333", "div3");
eq(String(-7 % 3), "-1", "mod");
eq(2 ** 10, 1024, "pow");
eq(String(1 / 0), "Infinity", "inf");
eq(String(0 / 0), "NaN", "nan");
eq(isNaN(parseInt("x")), true, "parseInt nan");
eq(parseInt("42px"), 42, "parseInt");
eq(parseInt("ff", 16), 255, "hex");
eq(parseFloat("3.25e2"), 325, "parseFloat");
eq((3.14159).toFixed(2), "3.14", "toFixed");
eq((255).toString(16), "ff", "radix");
eq(Math.round(2.5), 3, "round");
eq(Math.floor(-1.5), -2, "floor");
eq(Math.max(1, 5, 3), 5, "max");
eq(Math.abs(Math.sqrt(2) - 1.414213) < 0.0001, true, "sqrt");
eq(Math.abs(Math.sin(Math.PI / 6) - 0.5) < 0.001, true, "sin");
eq(Math.abs(Math.cos(Math.PI) + 1) < 0.001, true, "cos");
eq(Math.abs(Math.atan2(1, 1) - Math.PI / 4) < 0.001, true, "atan2");
eq(Math.abs(Math.log(Math.E) - 1) < 0.001, true, "log");
eq(Math.abs(Math.exp(2) - 7.389056) < 0.001, true, "exp");
eq(Math.abs(Math.pow(2, 0.5) - 1.414213) < 0.001, true, "pow frac");
eq(5 & 3, 1, "and"); eq(5 | 3, 7, "or"); eq(-1 >>> 28, 15, "ushr"); eq(1 << 31, -2147483648, "shl");
eq(~5, -6, "not");
eq(1e6, 1000000, "exp literal");
eq(0x1F, 31, "hex literal");
let r = Math.random(); eq(r >= 0 && r < 1, true, "random");
// strings
eq("abc".toUpperCase(), "ABC", "upper");
eq("a,b,,c".split(","), ["a", "b", "", "c"], "split");
eq("hello world".replace("o", "0"), "hell0 world", "replace");
eq("hello world".replace(/o/g, "0"), "hell0 w0rld", "replace re");
eq("2026-12-13".replace(/(\d+)-(\d+)-(\d+)/, "$3/$2/$1"), "13/12/2026", "groups");
eq("abc".padStart(5, "*"), "**abc", "padStart");
eq("  x ".trim(), "x", "trim");
eq(`a${1 + 1}b${"c"}`, "a2bc", "template");
eq("abcdef".slice(-3), "def", "slice");
eq("abcdef".substring(4, 1), "bcd", "substring");
eq("Hello".charCodeAt(1), 101, "charCode");
eq(String.fromCharCode(72, 105), "Hi", "fromCharCode");
eq("a-b_c".split(/[-_]/), ["a", "b", "c"], "split re");
eq("x1y22z333".match(/\d+/g), ["1", "22", "333"], "match g");
eq("foo bar".match(/(\w+) (\w+)/)[2], "bar", "match groups");
eq(/^[\w.]+@\w+\.com$/i.test("A.b@Site.COM"), true, "re test");
eq("aaa".replace(/a*?/g, "-"), "-a-a-a-", "lazy empty");
eq("abcabc".lastIndexOf("c"), 5, "lastIndexOf");
eq("ab".repeat(3), "ababab", "repeat");
eq("Price: 10".replace(/\d+/, m => m * 2), "Price: 20", "replace fn");
eq(/(a)|(b)/.exec("b")[2], "b", "alt groups");
eq(/(?=x)x/.test("x"), true, "lookahead");
eq(/\bfoo\b/.test("a foo b"), true, "word boundary");
eq(/(\w)\1/.test("hello"), true, "backref");
eq("a\tb\\n".length, 5, "escapes");
eq("A\x42", "AB", "unicode escape");
// arrays
let a = [3, 1, 2];
eq(a.sort(), [1, 2, 3], "sort");
eq([10, 9, 1].sort(), [1, 10, 9], "sort default str");
eq([10, 9, 1].sort((x, y) => x - y), [1, 9, 10], "sort fn");
eq([1, 2, 3].map(x => x * 2), [2, 4, 6], "map");
eq([1, 2, 3, 4].filter(x => x % 2), [1, 3], "filter");
eq([1, 2, 3].reduce((s, x) => s + x, 0), 6, "reduce");
eq([1, [2, [3]]].flat(), [1, 2, [3]], "flat");
eq([1, 2, 3].includes(2), true, "includes");
eq([1, 2, 3].indexOf(5), -1, "indexOf");
let s = [1, 2, 3, 4, 5]; eq(s.splice(1, 2, "a"), [2, 3], "splice ret"); eq(s, [1, "a", 4, 5], "splice");
eq([..."abc"], ["a", "b", "c"], "spread string");
eq([1, ...[2, 3], 4], [1, 2, 3, 4], "spread");
eq(Array.from({ length: 3 }, (_, i) => i * i), [0, 1, 4], "Array.from");
eq(new Array(3).fill(0), [0, 0, 0], "fill");
eq([3, 1, 2].join("-"), "3-1-2", "join");
eq([1, 2, 3].find(x => x > 1), 2, "find");
eq([1, 2].concat([3], 4), [1, 2, 3, 4], "concat");
let arr2 = []; arr2[5] = 1; eq(arr2.length, 6, "sparse length");
arr2.length = 2; eq(arr2.length, 2, "set length");
eq(Array.isArray([]), true, "isArray");
// objects
let o = { a: 1, "b c": 2, [`k${3}`]: 3, f() { return this.a; } };
eq(o.f(), 1, "method this");
eq(Object.keys(o), ["a", "b c", "k3", "f"], "keys");
eq(JSON.stringify({ x: [1, "y", null, true], z: { w: 1.5 } }), '{"x":[1,"y",null,true],"z":{"w":1.5}}', "stringify");
eq(JSON.parse('{"a":[1,2,{"b":"c\\n"}],"d":-1.5e1}').a[2].b, "c\n", "parse");
eq(JSON.parse("[1,2]").length, 2, "parse arr");
eq(JSON.stringify({ a: 1 }, null, 2), '{\n  "a": 1\n}', "stringify indent");
eq({ ...{ a: 1 }, b: 2 }, { a: 1, b: 2 }, "obj spread");
eq("a" in { a: 1 }, true, "in");
let od = { a: 1, b: 2 }; delete od.a; eq(Object.keys(od), ["b"], "delete");
eq(Object.entries({ x: 1 }), [["x", 1]], "entries");
eq(Object.assign({}, { a: 1 }, { b: 2 }), { a: 1, b: 2 }, "assign");
eq(o?.zz?.yy, undefined, "optional chain");
eq(null ?? "d", "d", "nullish");
let cnt = 0; let oo = { n: 0 }; oo.n ||= 5; eq(oo.n, 5, "||=");
// functions, closures, scope
function mk() { let c = 0; return () => ++c; }
const inc = mk(); inc(); inc(); eq(inc(), 3, "closure");
let fs = []; for (let i = 0; i < 3; i++) fs.push(() => i); eq(fs.map(f => f()), [0, 1, 2], "let per iteration");
var vs = []; for (var j = 0; j < 3; j++) vs.push(() => j); eq(vs.map(f => f()), [3, 3, 3], "var shared");
eq(hoisted(), "h", "hoisting"); function hoisted() { return "h"; }
eq(typeof undeclared, "undefined", "typeof undeclared");
function fact(n) { return n <= 1 ? 1 : n * fact(n - 1); } eq(fact(10), 3628800, "recursion");
function va() { return arguments.length; } eq(va(1, 2, 3), 3, "arguments");
function rest(a, ...b) { return b; } eq(rest(1, 2, 3), [2, 3], "rest");
function def(a, b = a + 1) { return b; } eq(def(1), 2, "default param");
eq(Math.max(...[1, 9, 3]), 9, "spread call");
const bound = function () { return this.v; }.bind({ v: 7 }); eq(bound(), 7, "bind");
eq((function (a, b) { return a + b; }).call(null, 1, 2), 3, "call");
eq((function (a, b) { return a + b; }).apply(null, [1, 2]), 3, "apply");
eq((() => { try { throw new Error("boom"); } catch (e) { return e.message; } finally { cnt++; } })(), "boom", "try catch");
eq(cnt, 1, "finally ran");
try { null.x; } catch (e) { eq(e instanceof TypeError, true, "TypeError"); }
try { undefinedFn(); } catch (e) { eq(e.name, "ReferenceError", "ReferenceError"); }
eq((() => { try { return 1; } finally { cnt++; } })(), 1, "finally with return");
// classes
class Animal { constructor(name) { this.name = name; } speak() { return this.name + " makes a sound"; } static kind() { return "animal"; } }
class Dog extends Animal { legs = 4; speak() { return super.speak() + " (woof)"; } }
const d = new Dog("Rex");
eq(d.speak(), "Rex makes a sound (woof)", "class extends");
eq(d.legs, 4, "class field");
eq(d instanceof Animal, true, "instanceof");
eq(Dog.kind(), "animal", "static inherited");
class MyErr extends Error { constructor(m) { super(m); this.name = "MyErr"; } }
try { throw new MyErr("bad"); } catch (e) { eq(String(e), "MyErr: bad", "custom error"); eq(e instanceof Error, true, "custom error instanceof"); }
function Old(x) { this.x = x; } Old.prototype.get = function () { return this.x; };
eq(new Old(5).get(), 5, "prototype ctor");
// control flow
let out = [];
for (const k in { a: 1, b: 2 }) out.push(k);
for (const v of [3, 4]) out.push(v);
let w = 0; while (true) { if (++w > 3) break; if (w == 2) continue; out.push("w" + w); }
do { out.push("do"); } while (false);
switch (3) { case 1: out.push("one"); case 3: out.push("three"); case 4: out.push("four"); break; default: out.push("def"); }
eq(out, ["a", "b", 3, 4, "w1", "w3", "do", "three", "four"], "control flow");
eq(1 == "1", true, "loose eq"); eq(null == undefined, true, "null==undef"); eq(0 === -0, true, "zero");
eq([1] + [2], "12", "array plus"); eq("3" * "4", 12, "str mul"); eq(1 + "2", "12", "concat");
eq(typeof null, "object", "typeof null"); eq(typeof function () { }, "function", "typeof fn");
// Map, Set, Date
const m = new Map([["a", 1]]); m.set("b", 2); eq(m.get("b"), 2, "map"); eq(m.size, 2, "map size");
eq([...new Set([1, 2, 2, 3])], [1, 2, 3], "set");
const dt = new Date(2026, 11, 13, 10, 30); eq(dt.getDay(), 0, "date weekday"); eq(dt.toISOString(), "2026-12-13T10:30:00.000Z", "iso");
eq(new Date(Date.now()).getFullYear(), 2026, "now");
eq(new Date("2024-02-29").getDate(), 29, "parse date");
// asi
let asi = 1
let asi2 = asi
+ 1
eq(asi2, 2, "asi");
// getters on string
eq("abc"[1], "b", "string index"); eq("abc".length, 3, "length");
// labels not supported, generators not; destructuring check below may fail (unsupported)
console.log("passes " + passes + ", fails " + fails);
