/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#ifndef ESCARGOT_V8_PROPERTY_FILTER_H
#define ESCARGOT_V8_PROPERTY_FILTER_H

namespace Escargot {

struct InterceptorKeyFilter {
    bool enumerableOnly = false;
    bool skipSymbols = false;
    bool skipStrings = false;
    bool skipIndices = false;
    bool keepNumbers = false;
    bool writableOnly = false;
    bool configurableOnly = false;
};

} // namespace Escargot

#endif
