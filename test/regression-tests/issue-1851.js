/* Copyright 2026-present Samsung Electronics Co., Ltd. and other contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Samsung/escargot#1851
(function () {
    function check(result, value, done) {
        if (result.value !== value || result.done !== done) {
            throw new Error("Unexpected generator result: " + JSON.stringify(result));
        }
    }

    function* returnsFromFinally() {
        try {
            yield "try";
        } catch (error) {
            yield error;
        } finally {
            return "finally";
        }
    }

    let generator = returnsFromFinally();
    check(generator.next(), "try", false);
    check(generator.throw("catch"), "catch", false);
    check(generator.next(), "finally", true);
    check(generator.next(), undefined, true);

    function* suspendsInFinally() {
        try {
            yield "try";
        } catch (error) {
            yield error;
            return "catch return";
        } finally {
            yield "finally";
        }
    }

    generator = suspendsInFinally();
    check(generator.next(), "try", false);
    check(generator.throw("catch"), "catch", false);
    check(generator.next(), "finally", false);
    check(generator.next(), "catch return", true);

    generator = suspendsInFinally();
    check(generator.next(), "try", false);
    check(generator.throw("catch"), "catch", false);
    check(generator.return("injected return"), "finally", false);
    check(generator.next(), "injected return", true);

    const rethrown = new Error("rethrown from catch");
    function* throwsFromCatch() {
        try {
            yield "try";
        } catch (error) {
            yield error;
            throw rethrown;
        } finally {
            yield "finally";
        }
    }

    generator = throwsFromCatch();
    check(generator.next(), "try", false);
    check(generator.throw("catch"), "catch", false);
    check(generator.next(), "finally", false);
    try {
        generator.next();
        throw new Error("Generator did not rethrow the catch exception");
    } catch (error) {
        if (error !== rethrown) throw error;
    }
    check(generator.next(), undefined, true);
})();
