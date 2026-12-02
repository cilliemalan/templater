// Regenerates spec.json from the specifications of handlebars.js (MIT licence,
// copyright 2011-2019 Yehuda Katz), of which it keeps the cases that need no JavaScript: no custom helpers or partials, no
// functions or other values that JSON lacks, and no options. Usage:
//
//   git clone --depth 1 -b v4.7.8 https://github.com/handlebars-lang/handlebars.js DIR
//   node test/handlebars/import.js DIR test/handlebars/spec.json
'use strict';

const fs = require('fs');
const path = require('path');
const vm = require('vm');

const [root, target] = process.argv.slice(2);
// The specifications replace console's methods.
const { log: print, error: report } = { log: console.log.bind(console), error: console.error.bind(console) };

const files = ['basic', 'blocks', 'builtins', 'data', 'helpers', 'partials', 'regressions', 'security',
  'subexpressions', 'whitespace-control'];

const cases = [];
const left = {}; // how many cases were left out, and why
let file, titles = [];

function leave(reason) {
  left[reason] = (left[reason] || 0) + 1;
}

// Whether a value survives JSON unchanged.
function isJson(value) {
  if (value === null || ['string', 'boolean'].includes(typeof value)) return true;
  if (typeof value === 'number') return Number.isFinite(value);
  if (typeof value !== 'object') return false;
  // By name, since the specifications run in another realm.
  const prototype = Object.getPrototypeOf(value);
  const name = prototype && prototype.constructor && prototype.constructor.name;
  if (Array.isArray(value) && Object.keys(value).length !== value.length) return false; // sparse
  return (Array.isArray(value) || name === 'Object') && Object.values(value).every(isJson);
}

// What we do not support, and so test only in our own tests: partials,
// decorators and `log`.
const unsupported = /\{\{~?#?\s*(>|\*|log\b)/;

// Cases that the checks above miss.
const excluded = {
  'helpers / helpers / registration / allows multiple globals': 'custom helpers',
};

class Bench {
  constructor(template) {
    this.template = template;
    this.input = {};
    this.reason = typeof template === 'string' ? null : 'not a template';
  }
  exclude(reason) { this.reason = this.reason || reason; return this; }
  withInput(input) { this.input = input; return this; }
  withMessage() { return this; }
  withHelper() { return this.exclude('custom helpers'); }
  withHelpers() { return this.exclude('custom helpers'); }
  withPartial() { return this.exclude('partials'); }
  withPartials() { return this.exclude('partials'); }
  withDecorator() { return this.exclude('decorators'); }
  withDecorators() { return this.exclude('decorators'); }
  withCompileOptions() { return this.exclude('options'); }
  withRuntimeOptions() { return this.exclude('options'); }
  toCompileTo(output) { this.add({ output }); }
  toThrow() { this.add({ error: true }); }
  add(expected) {
    const input = this.input === undefined ? {} : this.input;
    if (!isJson(input)) this.exclude('input that is not JSON');
    if (unsupported.test(this.template)) this.exclude('unsupported features');
    const name = [file, ...titles].join(' / ');
    if (excluded[name]) this.exclude(excluded[name]);
    if (this.reason) return leave(this.reason);
    const same = cases.filter((c) => c.name.replace(/ #\d+$/, '') === name).length;
    cases.push({ name: same ? `${name} #${same + 1}` : name, template: this.template, data: input, ...expected });
  }
}

// Anything the specifications use besides expectTemplate: whatever is done with
// it does nothing.
const anything = new Proxy(function () {}, {
  get: (_, key) => (key === Symbol.toPrimitive ? () => '' : key === 'then' ? undefined : anything),
  set: () => true,
  apply: () => anything,
  construct: () => anything,
});

let hooks = [];
const sandbox = {
  describe(title, body) {
    const outer = hooks;
    hooks = [...hooks];
    titles.push(title);
    body();
    titles.pop();
    hooks = outer;
  },
  it(title, body) {
    titles.push(title);
    try {
      for (const hook of hooks) hook();
      body.call({});
    } catch (error) {
      report(`${file} / ${titles.join(' / ')}: ${error.message}`);
    }
    titles.pop();
  },
  xit() {},
  beforeEach: (hook) => hooks.push(hook),
  afterEach() {},
  expectTemplate: (template) => new Bench(template),
  console: Object.create(console),
};
for (const name of ['Handlebars', 'handlebarsEnv', 'CompilerContext', 'sinon', 'expect', 'shouldThrow', 'equals',
  'equal', 'shouldCompileTo', 'shouldCompileToWithPartials', 'compileWithPartials']) {
  sandbox[name] = anything;
}
sandbox.global = sandbox;
sandbox.it.skip = () => {};
vm.createContext(sandbox);
for (file of files) {
  const source = path.join(root, 'spec', file + '.js');
  vm.runInContext(fs.readFileSync(source, 'utf8'), sandbox, { filename: source });
}

const lines = cases.map((c) => JSON.stringify(c));
fs.writeFileSync(target, `[\n${lines.join(',\n')}\n]\n`);
print(`${cases.length} cases. Left out:`, left);
