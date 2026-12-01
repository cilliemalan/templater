#include "templater/data.h"

#include <yyjson.h>

#include <new>

namespace templater {

Data::Data() : doc_(yyjson_read("{}", 2, YYJSON_READ_NOFLAG)) {
    if (!doc_) throw std::bad_alloc();
}

bool Data::parse(std::string_view json, DataError &error) {
    // Without YYJSON_READ_INSITU, yyjson copies its input and does not modify it.
    yyjson_read_err read_error{};
    std::unique_ptr<yyjson_doc, Free> doc(yyjson_read_opts(
        const_cast<char *>(json.data()), json.size(), YYJSON_READ_NOFLAG, nullptr, &read_error));
    if (!doc) {
        if (read_error.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION) throw std::bad_alloc();
        error.offset = read_error.pos;
        error.message = json.empty() ? "input is empty" : read_error.msg;
        return false;
    }
    doc_ = std::move(doc);
    return true;
}

yyjson_val *Data::root() const { return yyjson_doc_get_root(doc_.get()); }

void Data::Free::operator()(yyjson_doc *doc) const { yyjson_doc_free(doc); }

} // namespace templater
