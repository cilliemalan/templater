// Times the parsing and rendering of templates of 10 KB, 100 KB and 1 MiB, made
// by repeating a section of a typical HTML email. Prints a Markdown table, with
// the memory that a parsed template holds besides its text, which is what
// caching ASTs would cost.
//
//   engine_bench [seconds per measurement]

#include "templater/data.h"
#include "templater/render.h"
#include "templater/template.h"

#include <malloc.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::string_view section = R"(<table class="order">
  <tr>
    <td>{{customer.name}}</td>
    <td>{{insert customer.title "default=Customer"}}</td>
    {{#if customer.vip}}<td class="vip">VIP since {{formatDate customer.since "MMMM D, YYYY"}}</td>{{else}}<td></td>{{/if}}
  </tr>
  {{#each items as |item|}}
  <tr{{#if @first}} class="first"{{/if}}>
    <td>{{@index}}</td><td>{{item.sku}}</td><td>{{item.name}}</td>
    <td>{{#if (greaterThan item.quantity 1)}}{{item.quantity}} &times; {{/if}}{{item.price}}</td>
    {{#equals item.status "shipped"}}
    <td>Shipped {{formatDate item.shipped "YYYY-MM-DD HH:mm" "-08:00"}}</td>
    {{else}}
    <td>{{item.status}}</td>
    {{/equals}}
  </tr>
  {{/each}}
</table>
<p>
  {{#unless customer.optOut}}Unsubscribe <a href="{{links.unsubscribe}}">here</a>.{{/unless}}
  Total: {{order.total}} for {{length items}} items.
  Lorem ipsum dolor sit amet, consectetur adipiscing elit, sed do eiusmod tempor incididunt ut labore et dolore
  magna aliqua. Ut enim ad minim veniam, quis nostrud exercitation ullamco laboris nisi ut aliquip ex ea commodo.
</p>
)";

constexpr std::string_view json = R"({
  "customer": {"name": "Ada <Lovelace>", "title": "", "vip": true, "since": "2019-04-01T09:30:00Z", "optOut": false},
  "links": {"unsubscribe": "https://example.com/u?id=12345&t=abc"},
  "order": {"total": 1234.5},
  "items": [
    {"sku": "A-1", "name": "Widget", "quantity": 2, "price": 10.25, "status": "shipped", "shipped": 1709611629123},
    {"sku": "A-2", "name": "Gadget", "quantity": 1, "price": 99.99, "status": "pending"},
    {"sku": "B-7", "name": "Gizmo \"XL\"", "quantity": 5, "price": 3.5, "status": "shipped", "shipped": "2024-03-06"},
    {"sku": "C-3", "name": "Doohickey", "quantity": 1, "price": 0.99, "status": "backordered"},
    {"sku": "D-9", "name": "Thingamajig", "quantity": 3, "price": 42, "status": "shipped", "shipped": 1709711629123}
  ]
})";

std::string template_of(std::size_t size) {
    std::string result;
    while (result.size() + section.size() <= size) result += section;
    result.append(size - result.size(), ' ');
    return result;
}

// In the heap, and mapped for large blocks.
std::size_t allocated() {
    const struct mallinfo2 info = mallinfo2();
    return info.uordblks + info.hblkhd;
}

// The mean time of `run`, in microseconds, over at least `seconds`.
template <typename Run> double time(double seconds, Run run) {
    const auto start = Clock::now();
    std::size_t count = 0;
    do {
        run();
        ++count;
    } while (Clock::now() - start < std::chrono::duration<double>(seconds));
    return std::chrono::duration<double, std::micro>(Clock::now() - start).count() / static_cast<double>(count);
}

[[noreturn]] void fail(const std::string &message) {
    std::fprintf(stderr, "%s\n", message.c_str());
    std::exit(1);
}

} // namespace

int main(int argc, char **argv) {
    const double seconds = argc > 1 ? std::atof(argv[1]) : 1.0;
    templater::Data data;
    templater::DataError data_error;
    if (!data.parse(json, data_error)) fail("data: " + data_error.message);

    std::printf("| Template | Parse | Render | Total | Steps | Output | AST |\n|---|---|---|---|---|---|---|\n");
    const struct {
        const char *name;
        std::size_t size;
    } sizes[] = {{"10 KB", 10'000}, {"100 KB", 100'000}, {"1 MiB", std::size_t{1} << 20}};
    for (const auto &size : sizes) {
        const std::string source = template_of(size.size);
        templater::Template parsed;
        templater::TemplateError template_error;
        const std::size_t before = allocated();
        if (!parsed.parse(source, template_error)) fail("template: " + template_error.message);
        const std::size_t ast = allocated() - before - source.size();

        const double parse = time(seconds, [&] {
            if (!parsed.parse(source, template_error)) fail("template: " + template_error.message);
        });

        templater::RenderLimits limits;
        limits.max_steps = UINT64_MAX;
        std::string output;
        templater::RenderError error;
        const double render = time(seconds, [&] {
            if (!templater::render(parsed, data.root(), templater::OutputFormat::html, limits, output, error)) {
                fail("render: " + error.message);
            }
        });

        // The fewest steps that suffice.
        std::uint64_t low = 0, high = UINT64_C(1) << 40;
        while (low + 1 < high) {
            limits.max_steps = low + (high - low) / 2;
            std::string ignored;
            (templater::render(parsed, data.root(), templater::OutputFormat::html, limits, ignored, error) ? high
                                                                                                          : low) =
                limits.max_steps;
        }
        std::printf("| %s | %.0f µs | %.0f µs | %.2f ms | %llu | %zu KB | %zu KB |\n", size.name, parse, render,
                    (parse + render) / 1000, static_cast<unsigned long long>(high), output.size() / 1000, ast / 1000);
    }
    return 0;
}
