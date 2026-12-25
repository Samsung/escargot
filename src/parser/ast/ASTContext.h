/*
 * Copyright (c) 2019-present Samsung Electronics Co., Ltd
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301
 *  USA
 */

#ifndef ASTContext_h
#define ASTContext_h


namespace Escargot {

class ASTScopeContextNameInfo {
public:
    ASTScopeContextNameInfo()
    {
        m_isParameterName = false;
        m_isExplicitlyDeclaredOrParameterName = false;
        m_isVarDeclaration = false;
        m_lexicalBlockIndex = LEXICAL_BLOCK_INDEX_MAX;
        m_name = AtomicString();
    }

    AtomicString name() const
    {
        return m_name;
    }

    void setName(AtomicString name)
    {
        m_name = name;
    }

    bool isParameterName() const
    {
        return m_isParameterName;
    }

    void setIsParameterName(bool v)
    {
        m_isParameterName = v;
    }

    bool isExplicitlyDeclaredOrParameterName() const
    {
        return m_isExplicitlyDeclaredOrParameterName;
    }

    void setIsExplicitlyDeclaredOrParameterName(bool v)
    {
        m_isExplicitlyDeclaredOrParameterName = v;
    }

    bool isVarDeclaration() const
    {
        return m_isVarDeclaration;
    }

    void setIsVarDeclaration(bool v)
    {
        m_isVarDeclaration = v;
    }

    LexicalBlockIndex lexicalBlockIndex() const
    {
        return m_lexicalBlockIndex;
    }

    void setLexicalBlockIndex(LexicalBlockIndex v)
    {
        m_lexicalBlockIndex = v;
    }

private:
    bool m_isParameterName : 1;
    bool m_isExplicitlyDeclaredOrParameterName : 1;
    bool m_isVarDeclaration : 1;
    LexicalBlockIndex m_lexicalBlockIndex : 16;
    AtomicString m_name;
};

typedef TightVector<ASTScopeContextNameInfo, GCUtil::gc_malloc_atomic_allocator<ASTScopeContextNameInfo>> ASTScopeContextNameInfoVector;

// store only let, const names
class ASTBlockContextNameInfo {
public:
    ASTBlockContextNameInfo()
    {
        m_value = (size_t)AtomicString().string();
    }

    ASTBlockContextNameInfo(AtomicString name, bool isConstBinding, bool isUsingBinding)
    {
        m_value = (size_t)name.string();
        m_value |= isConstBinding ? 1 : 0;
        m_value |= isUsingBinding ? 2 : 0;
    }

    AtomicString name() const
    {
        return AtomicString((String *)((size_t)m_value & ~(1 | 2)));
    }

    void setName(AtomicString name)
    {
        m_value = (size_t)name.string() | isConstBinding() | isUsingBinding();
    }

    bool isConstBinding() const
    {
        return m_value & 1;
    }

    bool isUsingBinding() const
    {
        return m_value & 2;
    }

    void setIsConstBinding(bool v)
    {
        if (v)
            m_value = m_value | 1;
        else
            m_value = m_value & ~1;
    }

private:
    size_t m_value;
};

typedef TightVector<ASTBlockContextNameInfo, GCUtil::gc_malloc_atomic_allocator<ASTBlockContextNameInfo>> ASTBlockContextNameInfoVector;
// context for block in function or program
struct ASTBlockContext {
    ASTNodeType m_nodeType;
    LexicalBlockIndex m_blockIndex;
    LexicalBlockIndex m_parentBlockIndex;
    bool m_isSimpleCatchParameter : 1;
    ASTBlockContextNameInfoVector m_names;
    AtomicStringVector m_usingNames;
    AtomicStringVector m_funcDeclNames;
#ifndef NDEBUG
    ExtendedNodeLOC m_loc;
#endif

    // ASTBlockContext is allocated by ASTAllocator
    inline void *operator new(size_t size, ASTAllocator &allocator)
    {
        return allocator.allocate(size);
    }

    void *operator new(size_t size) = delete;
    void *operator new[](size_t size) = delete;
    void operator delete(void *) = delete;
    void operator delete[](void *) = delete;

    ASTBlockContext()
        : m_nodeType(ASTNodeType::ASTNodeTypeError)
        , m_blockIndex(LEXICAL_BLOCK_INDEX_MAX)
        , m_parentBlockIndex(LEXICAL_BLOCK_INDEX_MAX)
        , m_isSimpleCatchParameter(false)
#ifndef NDEBUG
        , m_loc(SIZE_MAX, SIZE_MAX, SIZE_MAX)
#endif
    {
    }
};

typedef Vector<ASTBlockContext *, GCUtil::gc_malloc_atomic_allocator<ASTBlockContext *>, ComputeReservedCapacityFunctionWithLog2<>> ASTBlockContextVector;

struct ASTScopeContextClassPrivateUsingInfo {
    typedef HashMap<AtomicString, StorePositiveNumberAsOddNumber, std::hash<AtomicString>, std::equal_to<AtomicString>,
                    GCUtil::gc_malloc_allocator<std::pair<AtomicString const, StorePositiveNumberAsOddNumber>>>
        FunctionContextVarMap;

    AtomicString m_name;
    size_t m_index;
    size_t m_lineNumber;
    size_t m_lineStart;

    ASTScopeContextClassPrivateUsingInfo(AtomicString name,
                                         size_t index,
                                         size_t lineNumber,
                                         size_t lineStart)
        : m_name(name)
        , m_index(index)
        , m_lineNumber(lineNumber)
        , m_lineStart(lineStart)
    {
    }
};

typedef Vector<ASTScopeContextClassPrivateUsingInfo, GCUtil::gc_malloc_atomic_allocator<ASTScopeContextClassPrivateUsingInfo>, ComputeReservedCapacityFunctionWithLog2<>> ASTScopeContextClassPrivateUsingInfoVector;

struct ASTScopeContext;

struct ASTClassInfo {
    bool m_hasSameNameOnParentClass;
    ASTClassInfo *m_parent;
    ASTClassInfo *m_firstChild;
    ASTClassInfo *m_lastChild;
    ASTClassInfo *m_nextSibling;
    AtomicStringVector m_classPrivateNames;
    ASTScopeContextClassPrivateUsingInfoVector m_classPrivateNameUsingInfo;

    ASTScopeContext *m_firstMethod;
    ASTScopeContext *m_lastMethod;


    void appendChild(ASTClassInfo *child)
    {
        ASSERT(child->m_nextSibling == nullptr);
        if (m_firstChild == nullptr) {
            m_firstChild = child;
            m_lastChild = child;
        } else {
            m_lastChild->m_nextSibling = child;
            m_lastChild = child;
        }
        child->m_parent = this;
    }

    ASTClassInfo *firstChild()
    {
        return m_firstChild;
    }

    ASTClassInfo *lastChild()
    {
        return m_lastChild;
    }

    ASTClassInfo *nextSibling()
    {
        return m_nextSibling;
    }

    void insertClassPrivateName(AtomicString name)
    {
        for (size_t i = 0; i < m_classPrivateNames.size(); i++) {
            if (m_classPrivateNames[i] == name) {
                return;
            }
        }
        m_classPrivateNames.pushBack(name);
    }

    void insertClassPrivateUsingName(AtomicString name, size_t index, size_t line, size_t column)
    {
        for (size_t i = 0; i < m_classPrivateNameUsingInfo.size(); i++) {
            if (m_classPrivateNameUsingInfo[i].m_name == name) {
                return;
            }
        }
        m_classPrivateNameUsingInfo.pushBack(ASTScopeContextClassPrivateUsingInfo(name, index, line, column));
    }

    // ASTClassInfo is allocated by ASTAllocator
    inline void *operator new(size_t size, ASTAllocator &allocator)
    {
        return allocator.allocate(size);
    }

    explicit ASTClassInfo()
        : m_hasSameNameOnParentClass(false)
        , m_parent(nullptr)
        , m_firstChild(nullptr)
        , m_lastChild(nullptr)
        , m_nextSibling(nullptr)
        , m_firstMethod(nullptr)
        , m_lastMethod(nullptr)

    {
    }
};

// context for function or program
struct ASTScopeContext {
    bool m_isStrict : 1;
#if defined(ESCARGOT_V8_COMPAT)
    bool m_v8EagerFunction : 1;
    bool m_v8ContainsClass : 1;
    bool m_v8ArrowExpressionBody : 1;
    bool m_v8ArrowParameter : 1;
#endif
    bool m_hasEval : 1;
    bool m_hasEvalInParameter : 1;
    bool m_hasWith : 1;
    bool m_inWith : 1;
    bool m_isArrowFunctionExpression : 1;
    // one expression only arrow function only contains one expression in body(no param, no placeholder, no brace)
    bool m_isOneExpressionOnlyVirtualArrowFunctionExpression : 1;
    // one function body only arrow function only contains one code block(no param, no placeholder, starts with brace)
    bool m_isFunctionBodyOnlyVirtualArrowFunctionExpression : 1;
    bool m_isClassConstructor : 1;
    bool m_isDerivedClassConstructor : 1;
    bool m_isObjectMethod : 1;
    bool m_isClassMethod : 1;
    bool m_isClassStaticMethod : 1;
    bool m_isGenerator : 1;
    bool m_isAsync : 1;
    bool m_hasThisExpression : 1;
    bool m_hasSuperOrNewTarget : 1;
    bool m_hasArrowParameterPlaceHolder : 1;
    bool m_hasParameterOtherThanIdentifier : 1;
    bool m_hasClassPrivateNameExpression : 1;
    bool m_allowSuperCall : 1;
    bool m_allowSuperProperty : 1;
    bool m_allowArguments : 1;
    bool m_hasExplicitArgumentsDeclaration : 1;
    bool m_hasBodyArgumentsVarDeclaration : 1;
    bool m_copiesAnnexBFunctionBinding : 1;
    bool m_needRareData : 1;
#ifndef ESCARGOT_DEBUGGER
    bool m_hasStringArguments : 1;
#endif
    unsigned int m_nodeType : 2; // it is actually NodeType but used on FunctionExpression, ArrowFunctionExpression and FunctionDeclaration only
    unsigned int m_functionLength : 16; // represent the number of consecutive identifier parameters from the start of parameter list (function length)
    unsigned int m_parameterCount : 16; // represent the number of parameter element nodes
    LexicalBlockIndex m_functionBodyBlockIndex : 16;
    LexicalBlockIndex m_lexicalBlockIndexFunctionLocatedIn : 16;
#ifndef ESCARGOT_DEBUGGER
    uint16_t m_parameterUsed : 16;
#endif
    ASTScopeContextNameInfoVector m_varNames;
    FunctionContextVarMap *m_varNamesMap;
    AtomicStringTightVector *m_classPrivateNames; // this is needed for direct eval in class & nested class
    AtomicStringTightVector m_parameters;
    AtomicString m_functionName;

    ASTScopeContext *m_firstChild;
    ASTScopeContext *m_nextSibling;
    ASTBlockContextVector m_childBlockScopes;

    ExtendedNodeLOC m_functionStartLOC;
#if !defined(NDEBUG) || defined(ESCARGOT_DEBUGGER)
    ExtendedNodeLOC m_bodyEndLOC;
#else
    NodeLOC m_bodyEndLOC;
#endif
    // location of the parameter list of a method with a computed key (index is SIZE_MAX otherwise)
    ExtendedNodeLOC m_paramsStartLOC;

#ifdef ESCARGOT_DEBUGGER
    // This field is storing line info data for class field initializers
    size_t m_debuggerLineStart;
#endif /* ESCARGOT_DEBUGGER */

    // ASTScopeContext is allocated by ASTAllocator
    inline void *operator new(size_t size, ASTAllocator &allocator)
    {
        return allocator.allocate(size);
    }

    void *operator new(size_t size) = delete;
    void *operator new[](size_t size) = delete;
    void operator delete(void *) = delete;
    void operator delete[](void *) = delete;

    void appendChild(ASTScopeContext *child)
    {
        ASSERT(child->m_nextSibling == nullptr);
        if (m_firstChild == nullptr) {
            m_firstChild = child;
        } else {
            ASTScopeContext *tail = firstChild();
            while (tail->m_nextSibling != nullptr) {
                tail = tail->m_nextSibling;
            }
            tail->m_nextSibling = child;
        }
    }

    ASTScopeContext *firstChild()
    {
        return m_firstChild;
    }

    ASTScopeContext *nextSibling()
    {
        return m_nextSibling;
    }

    size_t childCount()
    {
        size_t count = 0;
        ASTScopeContext *child = m_firstChild;
        while (child) {
            count++;
            child = child->nextSibling();
        }
        return count;
    }

    size_t findVarName(const AtomicString &name)
    {
        if (UNLIKELY(hasVarNamesMap())) {
            auto iter = m_varNamesMap->find(name);
            if (iter == m_varNamesMap->end()) {
                return SIZE_MAX;
            } else {
                return iter->second;
            }
        }

        auto &v = this->m_varNames;
        size_t size = v.size();

        if (LIKELY(size <= 12)) {
            size_t idx = SIZE_MAX;
            switch (size) {
            case 12:
                if (v[11].name() == name) {
                    idx = 11;
                }
                FALLTHROUGH;
#define TEST_ONCE(n)                                      \
    case n:                                               \
        if (idx == SIZE_MAX && v[n - 1].name() == name) { \
            idx = n - 1;                                  \
        }                                                 \
        FALLTHROUGH;
                TEST_ONCE(11)
                TEST_ONCE(10)
                TEST_ONCE(9)
                TEST_ONCE(8)
                TEST_ONCE(7)
                TEST_ONCE(6)
                TEST_ONCE(5)
                TEST_ONCE(4)
                TEST_ONCE(3)
                TEST_ONCE(2)
                TEST_ONCE(1)
#undef TEST_ONCE
            case 0:
                break;
            default:
                ASSERT_NOT_REACHED();
            }

            return idx;
        } else {
            for (size_t i = 0; i < size; i++) {
                if (v[i].name() == name) {
                    return i;
                }
            }
            return SIZE_MAX;
        }
    }

    ASTBlockContext *findBlock(LexicalBlockIndex blockIndex)
    {
        size_t b = m_childBlockScopes.size();
        for (size_t i = 0; i < b; i++) {
            if (m_childBlockScopes[i]->m_blockIndex == blockIndex) {
                return m_childBlockScopes[i];
            }
        }
        ASSERT_NOT_REACHED();
        return nullptr;
    }

    ASTBlockContext *findBlockFromBackward(LexicalBlockIndex blockIndex)
    {
        uint16_t b = (uint16_t)m_childBlockScopes.size() - 1;
        return m_childBlockScopes[findBlockIndexFromBackward(blockIndex, b)];
    }

    uint16_t findBlockIndexFromBackward(LexicalBlockIndex blockIndex, uint16_t fromIndex)
    {
        ASSERT(fromIndex < (uint16_t)m_childBlockScopes.size());
        for (int32_t i = fromIndex; i >= 0; i--) {
            if (m_childBlockScopes[(size_t)i]->m_blockIndex == blockIndex) {
                return i;
            }
        }
        ASSERT_NOT_REACHED();
        return LEXICAL_BLOCK_INDEX_MAX;
    }

    bool hasName(AtomicString name, LexicalBlockIndex blockIndex)
    {
        return hasNameAtBlock(name, blockIndex) || findVarName(name) != SIZE_MAX;
    }

    bool hasNameAtBlock(AtomicString name, LexicalBlockIndex blockIndex)
    {
        while (blockIndex != LEXICAL_BLOCK_INDEX_MAX) {
            ASTBlockContext *blockContext = findBlock(blockIndex);
            for (size_t i = 0; i < blockContext->m_names.size(); i++) {
                if (blockContext->m_names[i].name() == name) {
                    return true;
                }
            }

            blockIndex = blockContext->m_parentBlockIndex;
        }
        return false;
    }

    ALWAYS_INLINE bool hasVarNamesMap()
    {
        return m_varNamesMap;
    }

    void insertVarName(AtomicString name, LexicalBlockIndex blockIndex, bool isExplicitlyDeclaredOrParameterName, bool isVarDeclaration = true, bool isParameterName = false)
    {
        size_t idx = findVarName(name);

        if (idx != SIZE_MAX) {
            ASSERT(m_varNames[idx].name() == name);
            if (isVarDeclaration) {
                m_varNames[idx].setIsVarDeclaration(true);
            }
            if (isExplicitlyDeclaredOrParameterName) {
                m_varNames[idx].setIsExplicitlyDeclaredOrParameterName(isExplicitlyDeclaredOrParameterName);
            }
            return;
        }

        ASTScopeContextNameInfo info;
        info.setName(name);
        info.setIsParameterName(isParameterName);
        info.setIsExplicitlyDeclaredOrParameterName(isExplicitlyDeclaredOrParameterName);
        info.setIsVarDeclaration(isVarDeclaration);
        info.setLexicalBlockIndex(blockIndex);
        m_varNames.push_back(info);

        if (UNLIKELY(hasVarNamesMap())) {
            m_varNamesMap->insert(std::make_pair(name, m_varNames.size() - 1));
        } else if (UNLIKELY(m_varNames.size() > 36)) {
            m_varNamesMap = new (GC) FunctionContextVarMap;
            // m_varNamesMap should be allocated in the InterpretedCodeBlock's RareData
            m_needRareData = true;

            for (size_t i = 0; i < m_varNames.size(); i++) {
                m_varNamesMap->insert(std::make_pair(m_varNames[i].name(), i));
            }
        }
    }

    ASTBlockContext *insertBlockScope(ASTAllocator &allocator, LexicalBlockIndex blockIndex, LexicalBlockIndex parentBlockIndex, ExtendedNodeLOC loc)
    {
#ifndef NDEBUG
        size_t b = m_childBlockScopes.size();
        for (size_t i = 0; i < b; i++) {
            if (m_childBlockScopes[i]->m_blockIndex == blockIndex) {
                ASSERT_NOT_REACHED();
            }
        }
#endif

        ASTBlockContext *newContext = new (allocator) ASTBlockContext();
        newContext->m_blockIndex = blockIndex;
        newContext->m_parentBlockIndex = parentBlockIndex;
#ifndef NDEBUG
        newContext->m_loc = loc;
#endif
        m_childBlockScopes.push_back(newContext);

        return newContext;
    }

    bool insertNameAtBlock(AtomicString name, LexicalBlockIndex blockIndex, bool isConstBinding, bool isUsingBinding)
    {
        ASTBlockContext *blockContext = findBlockFromBackward(blockIndex);
        for (size_t i = 0; i < blockContext->m_names.size(); i++) {
            if (blockContext->m_names[i].name() == name) {
                return false;
            }
        }

        blockContext->m_names.push_back(ASTBlockContextNameInfo(name, isConstBinding, isUsingBinding));
        return true;
    }

    bool insertFuncDeclNameAtBlock(AtomicString name, LexicalBlockIndex blockIndex)
    {
        ASTBlockContext *blockContext = findBlockFromBackward(blockIndex);
        for (size_t i = 0; i < blockContext->m_funcDeclNames.size(); i++) {
            if (blockContext->m_funcDeclNames[i] == name) {
                return false;
            }
        }

        blockContext->m_funcDeclNames.push_back(name);
        return true;
    }

    bool blockHasName(AtomicString name, size_t blockIndex)
    {
        ASTBlockContext *blockContext = findBlockFromBackward(blockIndex);
        for (size_t i = 0; i < blockContext->m_names.size(); i++) {
            if (blockContext->m_names[i].name() == name) {
                return true;
            }
        }
        return false;
    }

    struct FindNameResult {
        bool isFinded;
        bool isVarName;
        LexicalBlockIndex lexicalBlockIndexIfExists;

        FindNameResult()
            : isFinded(false)
            , isVarName(false)
            , lexicalBlockIndexIfExists(LEXICAL_BLOCK_INDEX_MAX)
        {
        }
    };

    bool canDeclareName(AtomicString name, LexicalBlockIndex blockIndex, bool isVarName, bool isExplicitVariableDeclaration)
    {
        if (isVarName) {
            uint16_t findBlockIndex = m_childBlockScopes.size() - 1;
            findBlockIndex = findBlockIndexFromBackward(blockIndex, findBlockIndex);
            ASTBlockContext *cb = m_childBlockScopes[findBlockIndex];
            while (true) {
                size_t siz = cb->m_names.size();
                for (size_t i = 0; i < siz; i++) {
                    if (cb->m_names[i].name() == name) {
                        return false;
                    }
                }

                if (!isExplicitVariableDeclaration) {
                    break;
                }

                if (cb->m_parentBlockIndex == LEXICAL_BLOCK_INDEX_MAX) {
                    break;
                }
                findBlockIndex = findBlockIndexFromBackward(cb->m_parentBlockIndex, findBlockIndex - 1);
                cb = m_childBlockScopes[findBlockIndex];
            }
            if (isExplicitVariableDeclaration && blockIndex != m_functionBodyBlockIndex) {
                if (UNLIKELY(hasFuncDeclNameAtBlock(name, blockIndex))) {
                    return false;
                }
            }
        } else {
            if (blockHasName(name, blockIndex)) {
                return false;
            }

            size_t idx = findVarName(name);
            if (idx != SIZE_MAX) {
                if (m_varNames[idx].isExplicitlyDeclaredOrParameterName() && m_varNames[idx].lexicalBlockIndex() >= blockIndex) {
                    return false;
                }
            }
        }

        return true;
    }

    bool hasFuncDeclNameAtBlock(AtomicString fnName, LexicalBlockIndex blockIndex)
    {
        if (blockIndex == LEXICAL_BLOCK_INDEX_MAX) {
            return false;
        }

        uint16_t findBlockIndex = m_childBlockScopes.size() - 1;
        findBlockIndex = findBlockIndexFromBackward(blockIndex, findBlockIndex);
        ASTBlockContext *bc = m_childBlockScopes[findBlockIndex];
        while (true) {
            for (size_t i = 0; i < bc->m_funcDeclNames.size(); i++) {
                if (bc->m_funcDeclNames[i] == fnName) {
                    return true;
                }
            }
            if (bc->m_parentBlockIndex == LEXICAL_BLOCK_INDEX_MAX) {
                break;
                ;
            }
            findBlockIndex = findBlockIndexFromBackward(bc->m_parentBlockIndex, findBlockIndex - 1);
            bc = m_childBlockScopes[findBlockIndex];
        }

        return false;
    }

    explicit ASTScopeContext(ASTAllocator &allocator, bool isStrict = false)
        : m_isStrict(isStrict)
#if defined(ESCARGOT_V8_COMPAT)
        , m_v8EagerFunction(false)
        , m_v8ContainsClass(false)
        , m_v8ArrowExpressionBody(false)
        , m_v8ArrowParameter(false)
#endif
        , m_hasEval(false)
        , m_hasEvalInParameter(false)
        , m_hasWith(false)
        , m_inWith(false)
        , m_isArrowFunctionExpression(false)
        , m_isOneExpressionOnlyVirtualArrowFunctionExpression(false)
        , m_isFunctionBodyOnlyVirtualArrowFunctionExpression(false)
        , m_isClassConstructor(false)
        , m_isDerivedClassConstructor(false)
        , m_isObjectMethod(false)
        , m_isClassMethod(false)
        , m_isClassStaticMethod(false)
        , m_isGenerator(false)
        , m_isAsync(false)
        , m_hasThisExpression(false)
        , m_hasSuperOrNewTarget(false)
        , m_hasArrowParameterPlaceHolder(false)
        , m_hasParameterOtherThanIdentifier(false)
        , m_hasClassPrivateNameExpression(false)
        , m_allowSuperCall(false)
        , m_allowSuperProperty(false)
        , m_allowArguments(true)
        , m_hasExplicitArgumentsDeclaration(false)
        , m_hasBodyArgumentsVarDeclaration(false)
        , m_copiesAnnexBFunctionBinding(false)
        , m_needRareData(false)
#ifndef ESCARGOT_DEBUGGER
        , m_hasStringArguments(false)
#endif
        , m_nodeType(ASTNodeType::Program)
        , m_functionLength(0)
        , m_parameterCount(0)
        , m_functionBodyBlockIndex(0)
        , m_lexicalBlockIndexFunctionLocatedIn(LEXICAL_BLOCK_INDEX_MAX)
#ifndef ESCARGOT_DEBUGGER
        , m_parameterUsed(0)
#endif
        , m_varNamesMap(nullptr)
        , m_classPrivateNames(nullptr)
        , m_firstChild(nullptr)
        , m_nextSibling(nullptr)
        , m_functionStartLOC(1, 1, 0) // set default start location at the start of the code
#if !(defined NDEBUG) || defined ESCARGOT_DEBUGGER
        , m_bodyEndLOC(SIZE_MAX, SIZE_MAX, SIZE_MAX)
#else
        , m_bodyEndLOC(SIZE_MAX)
#endif
        , m_paramsStartLOC(SIZE_MAX, SIZE_MAX, SIZE_MAX)
#ifdef ESCARGOT_DEBUGGER
        , m_debuggerLineStart(SIZE_MAX)
#endif /* ESCARGOT_DEBUGGER */
    {
    }
};
} // namespace Escargot

namespace std {

template <>
struct is_fundamental<Escargot::ASTScopeContextNameInfo> : public true_type {
};
} // namespace std

#endif
