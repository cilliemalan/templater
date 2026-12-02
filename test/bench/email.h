// A section of a typical HTML email, its data, and templates of any size made
// by repeating it. Shared by the benchmarks.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace bench {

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

inline std::string template_of(std::size_t size) {
    std::string result;
    while (result.size() + section.size() <= size) result += section;
    result.append(size - result.size(), ' ');
    return result;
}

} // namespace bench
