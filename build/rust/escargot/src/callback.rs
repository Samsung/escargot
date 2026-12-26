// Copyright (c) 2026-present Samsung Electronics Co., Ltd
// SPDX-License-Identifier: LGPL-2.1-or-later

//! JavaScript functions implemented by Rust closures.
//!
//! The engine owns one `Rc<Callback>` per function, as the `data` pointer of the
//! C API. GC can finalize it in the middle of any engine call that allocates,
//! where neither the engine nor user code (a captured value's `Drop`) may run.
//! `release` therefore only moves it to `Released`, and `Released::drain` drops
//! it from ordinary Rust code later.

use super::*;
use std::any::Any;
use std::cell::Cell;
use std::ffi::c_void;
use std::ops::Deref;
use std::panic::{catch_unwind, resume_unwind, AssertUnwindSafe};

/// The engine pads missing arguments up to `length` on the native stack, beyond
/// what its stack check accounts for. Lengths in the tens of thousands overflow
/// the stack instead of throwing a `RangeError`.
const MAX_LENGTH: u32 = 1024;

type Function = dyn Fn(&Context, &Arguments) -> Result<Value>;

/// The arguments of one call from JavaScript; dereferences to a slice of them.
///
/// The slice holds what the caller passed, which can be fewer or more values
/// than the declared length. Prefer `get(i)` to indexing: an index out of range
/// panics, which JavaScript sees as a generic `TypeError`.
#[derive(Debug)]
pub struct Arguments {
    receiver: Value,
    values: Vec<Value>,
    new_target: Option<Value>,
}

impl Arguments {
    /// The `this` value; `undefined` in a constructor call.
    pub fn receiver(&self) -> &Value {
        &self.receiver
    }

    /// `new.target`, present only when called as a constructor.
    pub fn new_target(&self) -> Option<&Value> {
        self.new_target.as_ref()
    }
}

impl Deref for Arguments {
    type Target = [Value];
    fn deref(&self) -> &[Value] {
        &self.values
    }
}

/// Resources whose release had to be postponed. Shared by all VMs of a runtime,
/// because a collection covers all of them.
#[derive(Default)]
pub(crate) struct Released {
    callbacks: RefCell<Vec<Rc<Callback>>>,
    contexts: RefCell<Vec<ffi::escargot_context>>,
    draining: Cell<bool>,
}

impl Released {
    /// Destroy a context, or keep it for `retry_contexts` while it is executing.
    /// That happens when a callback drops the last handle of its own context.
    pub(crate) fn destroy_context(&self, context: ffi::escargot_context) {
        if unsafe { ffi::escargot_context_destroy(context) } == ffi::ESCARGOT_INVALID_STATE {
            self.contexts.borrow_mut().push(context);
        }
    }

    pub(crate) fn retry_contexts(&self) {
        for context in self.contexts.take() {
            self.destroy_context(context);
        }
    }

    /// Drop the queued closures. Called after engine calls that can allocate,
    /// once their result is rooted. A queued closure can own the last handles of
    /// a VM, so leaving it in the queue could keep that VM alive with nobody
    /// left to drain.
    pub(crate) fn drain(&self) {
        self.retry_contexts();
        // Dropping a closure runs user code, which can get here again. Leave the
        // rest to the outer loop: recursing per closure overflows the stack.
        if self.draining.replace(true) {
            return;
        }
        // Likewise, finish the queue before passing on a panic from user code.
        let mut panic = None;
        loop {
            // End the borrow before dropping the closure.
            let Some(callback) = self.callbacks.borrow_mut().pop() else {
                break;
            };
            if let Err(payload) = catch_unwind(AssertUnwindSafe(|| drop(callback))) {
                if panic.is_none() {
                    panic = Some(payload);
                } else {
                    discard(payload);
                }
            }
        }
        self.draining.set(false);
        if let Some(payload) = panic {
            // Called from a destructor while unwinding: a second panic would
            // abort the process.
            if std::thread::panicking() {
                return discard(payload);
            }
            resume_unwind(payload);
        }
    }
}

/// Drop a panic payload, whose destructor is user code and can panic as well.
fn discard(payload: Box<dyn Any + Send>) {
    if let Err(payload) = catch_unwind(AssertUnwindSafe(|| drop(payload))) {
        std::mem::forget(payload);
    }
}

struct Callback {
    function: Box<Function>,
    // Weak, or a function reachable from its own global would leak the VM.
    context: Weak<ContextInner>,
    vm: Weak<VmInner>,
    released: Rc<Released>,
}

impl Callback {
    /// The realm of the function, even if the host dropped its `Context` while
    /// another context of the VM still references the function.
    fn context(&self, raw: ffi::escargot_context) -> Result<Context> {
        if let Some(context) = self.context.upgrade() {
            return Ok(Context(context));
        }
        let vm = self
            .vm
            .upgrade()
            .ok_or(Error::Api(ffi::ESCARGOT_INVALID_STATE))?;
        let mut global = ptr::null_mut();
        check(unsafe {
            ffi::escargot_reference_create(ffi::escargot_context_get_global(raw), &mut global)
        })?;
        Ok(Context(Rc::new(ContextInner {
            raw: nonnull(raw)?,
            borrowed_global: Some(nonnull(global)?),
            vm,
        })))
    }

    /// # Safety
    /// The pointers must be those the engine passed to `invoke`.
    unsafe fn call(
        &self,
        context: ffi::escargot_context,
        receiver: ffi::escargot_value,
        arguments: &[ffi::escargot_value],
        new_target: ffi::escargot_value,
        out: *mut ffi::escargot_value,
    ) -> Result<ffi::escargot_status> {
        let context = self.context(context)?;
        let arguments = Arguments {
            receiver: context.root(receiver)?,
            values: arguments
                .iter()
                .map(|value| context.root(*value))
                .collect::<Result<_>>()?,
            new_target: if new_target.is_null() {
                None
            } else {
                Some(context.root(new_target)?)
            },
        };
        let (status, value) = match (self.function)(&context, &arguments) {
            Ok(value) => (ffi::ESCARGOT_OK, value),
            Err(Error::JavaScript(exception)) => (ffi::ESCARGOT_PENDING_EXCEPTION, exception.value),
            Err(error) => return Err(error),
        };
        context.require_vm(&[&value])?;
        // The caller's stack slot roots the value once our reference is gone.
        unsafe { *out = value.raw() };
        Ok(status)
    }
}

unsafe extern "C" fn invoke(
    context: ffi::escargot_context,
    receiver: ffi::escargot_value,
    argc: usize,
    argv: *const ffi::escargot_value,
    new_target: ffi::escargot_value,
    data: *mut c_void,
    out: *mut ffi::escargot_value,
) -> ffi::escargot_status {
    // Every destructor that can run user code has to run inside catch_unwind.
    catch_unwind(AssertUnwindSafe(|| {
        // Share ownership for the duration of the call: the function can become
        // unreachable, and its closure be drained, while it is still running.
        let callback = unsafe {
            let data = data.cast_const().cast::<Callback>();
            Rc::increment_strong_count(data);
            Rc::from_raw(data)
        };
        let arguments = if argc == 0 {
            &[]
        } else {
            unsafe { std::slice::from_raw_parts(argv, argc) }
        };
        unsafe { callback.call(context, receiver, arguments, new_target, out) }
            .unwrap_or(ffi::ESCARGOT_INTERNAL_ERROR)
    }))
    .unwrap_or_else(|payload| {
        discard(payload);
        ffi::ESCARGOT_INTERNAL_ERROR
    })
}

unsafe extern "C" fn release(data: *mut c_void) {
    let callback = unsafe { Rc::from_raw(data.cast_const().cast::<Callback>()) };
    let released = callback.released.clone();
    released.callbacks.borrow_mut().push(callback);
}

impl Context {
    /// Create a JavaScript function that calls `function`.
    ///
    /// `length` is the function's `length` property, at most 1024; it does not
    /// limit the arguments. The closure receives the context the function was created in.
    ///
    /// ```
    /// # let runtime = escargot::Runtime::new()?;
    /// # let context = runtime.vm()?.context()?;
    /// let add = context.function("add", 2, |cx, args| {
    ///     let [a, b] = &args[..] else {
    ///         return Err(escargot::Error::thrown(cx.string("two numbers, please")?));
    ///     };
    ///     cx.number(a.as_number()? + b.as_number()?)
    /// })?;
    /// context.set(&context.global()?, &context.string("add")?, &add)?;
    /// assert_eq!(context.eval("add(40, 2)", "add.js")?.as_number()?, 42.0);
    /// # Ok::<(), escargot::Error>(())
    /// ```
    ///
    /// # Errors
    /// [`Error::JavaScript`] throws its value in the caller; see
    /// [`Error::thrown`]. Any other error, a panic, and a value from another VM
    /// become a generic `TypeError`. Creation itself fails with [`Error::Api`]
    /// if `length` is too large.
    ///
    /// # Lifetime of the closure
    /// The closure is dropped once: some time after GC finds the function
    /// unreachable, or with the VM. That happens inside a later call into this
    /// crate, never inside the collection.
    ///
    /// If a destructor in the closure panics, that later call panics, even though
    /// it can be unrelated, such as [`Runtime::gc`] or the creation of another
    /// function. The panic is discarded if the thread is already unwinding.
    ///
    /// Do not capture a [`Value`], [`Context`], or [`Vm`] of the VM the function
    /// belongs to. They are strong handles that GC cannot see through, and each
    /// of them keeps the VM alive until GC finds the function unreachable. If
    /// the function stays reachable, for example from the global object, that
    /// never happens and the runtime stays locked to this thread. The same
    /// happens if two VMs have such functions that capture handles of each
    /// other. Even for an unreachable function, dropping your own handles does
    /// not run GC. Use the context passed to the closure, and keep JavaScript
    /// state in JavaScript objects reachable from it or from
    /// [`Arguments::receiver`].
    pub fn function(
        &self,
        name: &str,
        length: u32,
        function: impl Fn(&Context, &Arguments) -> Result<Value> + 'static,
    ) -> Result<Value> {
        self.create_function(name, length, false, Box::new(function))
    }

    /// Like [`Context::function`], but the function can also be called with
    /// `new`. The closure must then return the new object; anything else throws
    /// a `TypeError`. [`Arguments::new_target`] tells the two calls apart.
    ///
    /// The engine does not link the new object to the prototype of the
    /// constructor. Without that link, `instanceof` is false and the methods of
    /// a class that extends the constructor are missing, both silently. Link it
    /// in the closure:
    ///
    /// ```
    /// # let runtime = escargot::Runtime::new()?;
    /// # let context = runtime.vm()?.context()?;
    /// let point = context.constructor("Point", 0, |cx, args| {
    ///     let Some(new_target) = args.new_target() else {
    ///         return Err(escargot::Error::thrown(cx.string("use new")?));
    ///     };
    ///     let object = cx.object()?;
    ///     let prototype = cx.get(new_target, &cx.string("prototype")?)?;
    ///     cx.set(&object, &cx.string("__proto__")?, &prototype)?;
    ///     Ok(object)
    /// })?;
    /// context.set(&context.global()?, &context.string("Point")?, &point)?;
    /// let source = "class Q extends Point { m() { return this instanceof Point } }; new Q().m()";
    /// assert!(context.eval(source, "point.js")?.as_boolean()?);
    /// # Ok::<(), escargot::Error>(())
    /// ```
    pub fn constructor(
        &self,
        name: &str,
        length: u32,
        function: impl Fn(&Context, &Arguments) -> Result<Value> + 'static,
    ) -> Result<Value> {
        self.create_function(name, length, true, Box::new(function))
    }

    fn create_function(
        &self,
        name: &str,
        length: u32,
        constructible: bool,
        function: Box<Function>,
    ) -> Result<Value> {
        if length > MAX_LENGTH {
            return Err(Error::Api(ffi::ESCARGOT_INVALID_ARGUMENT));
        }
        let callback = Rc::new(Callback {
            function,
            context: Rc::downgrade(&self.0),
            vm: Rc::downgrade(&self.0.vm),
            released: self.0.vm.runtime.released.clone(),
        });
        let data = Rc::into_raw(callback);
        let mut status = ffi::ESCARGOT_INTERNAL_ERROR;
        let result = self.execute(|out| {
            status = unsafe {
                ffi::escargot_function_create_with_finalizer(
                    self.raw(),
                    name.as_ptr().cast(),
                    name.len(),
                    length,
                    constructible.into(),
                    Some(invoke),
                    data.cast_mut().cast(),
                    Some(release),
                    out,
                )
            };
            status
        });
        if status != ffi::ESCARGOT_OK {
            // The engine takes ownership only on success.
            drop(unsafe { Rc::from_raw(data) });
        }
        result
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::tests::{exception, session, TEST_LOCK};

    fn define(context: &Context, name: &str, value: &Value) {
        let key = context.string(name).unwrap();
        assert!(context
            .set(&context.global().unwrap(), &key, value)
            .unwrap());
    }

    fn number(context: &Context, source: &str) -> f64 {
        context
            .eval(source, "test.js")
            .unwrap()
            .as_number()
            .unwrap()
    }

    fn text(context: &Context, source: &str) -> String {
        context.eval(source, "test.js").unwrap().to_utf8().unwrap()
    }

    /// Counts how often it was dropped, and optionally runs code when it is.
    struct OnDrop(Rc<Cell<usize>>, Option<Box<dyn Fn()>>);
    impl Drop for OnDrop {
        fn drop(&mut self) {
            self.0.set(self.0.get() + 1);
            if let Some(run) = &self.1 {
                run();
            }
        }
    }

    /// A function on the global object that counts the drops of its closure.
    fn define_counted(context: &Context, name: &str, drops: &Rc<Cell<usize>>) {
        let guard = OnDrop(drops.clone(), None);
        let function = context.function(name, 0, move |cx, _| {
            let _ = &guard;
            cx.number(42.0)
        });
        define(context, name, &function.unwrap());
    }

    // Overwrite stale pointers that the conservative stack scan could find.
    #[inline(never)]
    fn clobber_stack() {
        std::hint::black_box([0usize; 4096]);
    }

    #[test]
    fn functions_receive_arguments_receiver_and_name() {
        let (_lock, _runtime, context) = session();
        let function = context.function("describe", 2, |cx, args| {
            assert!(args.new_target().is_none());
            let mut out = format!("{:?}:", args.receiver().value_type()?);
            for value in args.iter() {
                out += &cx.coerce_to_string(value)?.to_utf8()?;
                out += ",";
            }
            cx.string(&out)
        });
        define(&context, "f", &function.unwrap());
        assert_eq!(text(&context, "f.name + f.length"), "describe2");
        assert_eq!(text(&context, "f()"), "Undefined:");
        assert_eq!(text(&context, "f.call({}, 1.5)"), "Object:1.5,");
        assert_eq!(
            text(&context, "f.call('x', 1, 'b', null, 2n)"),
            "String:1,b,null,2,"
        );
        assert_eq!(
            text(&context, "f(...Array(300).keys()).length + ''"),
            "1100"
        );
        assert_eq!(
            text(&context, "try { new f } catch (e) { e.name }"),
            "TypeError"
        );
    }

    #[test]
    fn constructors_see_new_target_and_must_return_an_object() {
        let (_lock, _runtime, context) = session();
        let point = context.constructor("Point", 1, |cx, args| {
            if args.new_target().is_none() {
                return cx.string("called");
            }
            assert_eq!(args.receiver().value_type()?, ValueType::Undefined);
            let Some(x) = args.first() else {
                return cx.undefined();
            };
            let object = cx.object()?;
            cx.set(&object, &cx.string("x")?, x)?;
            Ok(object)
        });
        define(&context, "Point", &point.unwrap());
        assert_eq!(number(&context, "new Point(42).x"), 42.0);
        assert_eq!(text(&context, "Point(42)"), "called");
        assert_eq!(
            text(&context, "try { new Point } catch (e) { e.name }"),
            "TypeError"
        );
    }

    #[test]
    fn errors_and_panics_become_exceptions() {
        let (_lock, runtime, context) = session();
        let other = runtime.vm().unwrap().context().unwrap();
        let function = context.function("fail", 1, move |cx, args| {
            match args[0].as_number()? as u32 {
                0 => Err(Error::thrown(cx.string("reason")?)),
                1 => Err(Error::thrown(cx.undefined()?)),
                2 => cx.eval("throw new RangeError('inner')", "inner.js"),
                3 => panic!("expected by the test"),
                4 => other.object(),
                5 => Err(Error::thrown(other.object()?)),
                _ => cx.undefined(),
            }
        });
        define(&context, "fail", &function.unwrap());
        context
            .eval(
                "function caught(...a) { try { fail(...a); return 'none' } catch (e) { return String(e) } }",
                "caught.js",
            )
            .unwrap();
        assert_eq!(text(&context, "caught(0)"), "reason");
        assert_eq!(text(&context, "caught(1)"), "undefined");
        assert_eq!(text(&context, "caught(2)"), "RangeError: inner");
        for failure in ["3", "4", "5", "'not a number'", ""] {
            assert_eq!(
                text(&context, &format!("caught({failure})")),
                "TypeError: Native callback failed"
            );
        }
        assert_eq!(text(&context, "caught(6)"), "none");
        let error = context.eval("fail(0)", "uncaught.js").unwrap_err();
        assert_eq!(exception(error).value.to_utf8().unwrap(), "reason");
    }

    #[test]
    fn callbacks_can_reenter_the_engine_and_allocate() {
        let (_lock, runtime, context) = session();
        let function = context.function("fib", 1, move |cx, args| {
            let n = args[0].as_number()?;
            if n < 2.0 {
                runtime.gc()?;
                return cx.number(n);
            }
            let next = cx.eval("(n => fib(n - 1) + fib(n - 2))", "fib.js")?;
            cx.call(&next, args.receiver(), &args[..1])
        });
        define(&context, "fib", &function.unwrap());
        assert_eq!(number(&context, "fib(9)"), 34.0);
        // Neither the arguments nor the result may be lost to a collection.
        let echo = context.function("echo", 1, |cx, args| {
            cx.eval(
                "for (let i = 0; i < 20000; i++) new Array(64).fill(i)",
                "gc.js",
            )?;
            Ok(args[0].clone())
        });
        define(&context, "echo", &echo.unwrap());
        assert_eq!(number(&context, "echo({ x: [0.5] }).x[0]"), 0.5);
    }

    #[test]
    fn unbounded_recursion_throws() {
        let (_lock, _runtime, context) = session();
        let function = context.function("recurse", 0, |cx, _| cx.eval("recurse()", "recurse.js"));
        define(&context, "recurse", &function.unwrap());
        assert_eq!(
            text(&context, "try { recurse() } catch (e) { e.name }"),
            "RangeError"
        );
    }

    #[test]
    fn unreachable_closures_are_dropped_once() {
        let (_lock, runtime, context) = session();
        let drops = Rc::new(Cell::new(0));
        define_counted(&context, "kept", &drops);
        for _ in 0..200 {
            define_counted(&context, "replaced", &drops);
        }
        clobber_stack();
        runtime.gc().unwrap();
        assert!((150..=200).contains(&drops.get()), "{}", drops.get());
        assert_eq!(number(&context, "kept()"), 42.0);
        drop(context);
        assert_eq!(drops.get(), 201);
    }

    #[test]
    fn dropped_closures_can_use_the_engine() {
        let (_lock, runtime, context) = session();
        let drops = Rc::new(Cell::new(0));
        let other = runtime.vm().unwrap().context().unwrap();
        for _ in 0..50 {
            let (other, runtime) = (other.clone(), runtime.clone());
            let guard = OnDrop(
                drops.clone(),
                Some(Box::new(move || {
                    other
                        .eval("[1, 2, 3].map(x => ({ x }))", "drop.js")
                        .unwrap();
                    runtime.gc().unwrap();
                })),
            );
            context
                .function("", 0, move |cx, _| {
                    let _ = &guard;
                    cx.undefined()
                })
                .unwrap();
        }
        drop(other);
        // Released inside an evaluation, and dropped before it returns to us.
        context
            .eval(
                "for (let i = 0; i < 100000; i++) new Array(64).fill(i)",
                "gc.js",
            )
            .unwrap();
        assert!(drops.get() > 0);
        drop(context);
        assert_eq!(drops.get(), 50);
    }

    #[test]
    fn a_closure_survives_its_own_release_while_running() {
        let (_lock, runtime, context) = session();
        let drops = Rc::new(Cell::new(0));
        for _ in 0..20 {
            let guard = OnDrop(drops.clone(), None);
            let (runtime, drops) = (runtime.clone(), drops.clone());
            let function = context.function("once", 0, move |cx, _| {
                let before = drops.get();
                cx.eval("delete globalThis.once", "delete.js")?;
                clobber_stack();
                runtime.gc()?;
                // An earlier closure can go away here, but never this one.
                assert!(guard.0.get() < 20 && drops.get() >= before);
                cx.number(7.0)
            });
            define(&context, "once", &function.unwrap());
            assert_eq!(number(&context, "once()"), 7.0);
        }
        // Model the collector finding a running function unreachable, which the
        // conservative stack scan makes unlikely above.
        let released = runtime.0.released.clone();
        let slot: Rc<Cell<*const Callback>> = Rc::new(Cell::new(ptr::null()));
        let (seen, guard) = (Rc::new(Cell::new(0)), OnDrop(Rc::default(), None));
        let callback = Rc::new(Callback {
            function: Box::new({
                let (slot, seen, count) = (slot.clone(), seen.clone(), guard.0.clone());
                move |cx, _| {
                    let _ = &guard;
                    unsafe { release(slot.get().cast_mut().cast()) };
                    let value = cx.number(1.0)?;
                    seen.set(count.get() + 1);
                    Ok(value)
                }
            }),
            context: Rc::downgrade(&context.0),
            vm: Rc::downgrade(&context.0.vm),
            released,
        });
        let alive = Rc::downgrade(&callback);
        slot.set(Rc::into_raw(callback));
        let mut out = ptr::null_mut();
        let status = unsafe {
            invoke(
                context.raw(),
                ffi::escargot_value_undefined(),
                0,
                ptr::null(),
                ptr::null_mut(),
                slot.get().cast_mut().cast(),
                &mut out,
            )
        };
        assert_eq!(status, ffi::ESCARGOT_OK);
        assert_eq!(seen.get(), 1, "dropped while running");
        assert!(alive.upgrade().is_none());
    }

    #[test]
    fn a_function_outlives_the_context_handle_it_was_created_in() {
        let (_lock, runtime, context) = session();
        let saved = Rc::new(RefCell::new(None));
        {
            let realm = context.0.vm.clone();
            let realm = Vm(realm).context().unwrap();
            realm.eval("var secret = 42", "realm.js").unwrap();
            let slot = saved.clone();
            let function = realm.function("f", 0, move |cx, _| {
                *slot.borrow_mut() = Some(cx.clone());
                cx.eval("secret", "secret.js")
            });
            define(&context, "f", &function.unwrap());
        }
        runtime.gc().unwrap();
        assert_eq!(number(&context, "f()"), 42.0);
        // The handle passed to the closure keeps working after the call, too.
        context.eval("delete globalThis.f", "delete.js").unwrap();
        runtime.gc().unwrap();
        let realm = saved.take().unwrap();
        assert_eq!(number(&realm, "secret"), 42.0);
    }

    #[test]
    fn a_callback_can_drop_the_last_handle_of_its_context() {
        let (lock, runtime, context) = session();
        let weak = Rc::downgrade(&runtime.0);
        let slot = Rc::new(RefCell::new(None));
        let realm = Vm(context.0.vm.clone()).context().unwrap();
        let taken = slot.clone();
        let function = realm.function("f", 0, move |cx, _| {
            drop(taken.take());
            cx.eval("40 + 2", "after.js")
        });
        define(&context, "f", &function.unwrap());
        *slot.borrow_mut() = Some(realm);
        assert_eq!(number(&context, "f()"), 42.0);
        assert_eq!(number(&context, "f()"), 42.0);
        drop((context, runtime));
        // Fails if the context was leaked: the runtime could not be finalized.
        assert!(weak.upgrade().is_none());
        assert_runtime_is_free();
        drop(lock);
    }

    // RuntimeInner keeps the process-wide lock if the engine was not finalized.
    fn assert_runtime_is_free() {
        assert!(std::thread::spawn(|| Runtime::new().is_ok())
            .join()
            .unwrap());
    }

    #[test]
    fn the_vm_drops_reachable_closures_and_the_runtime_is_released() {
        let _lock = TEST_LOCK.lock().unwrap_or_else(|error| error.into_inner());
        let drops = Rc::new(Cell::new(0));
        let runtime = Runtime::new().unwrap();
        let context = runtime.vm().unwrap().context().unwrap();
        define_counted(&context, "a", &drops);
        // Handles of the runtime and of a VM without a function that refers
        // back to this one do not form a cycle.
        let other = runtime.vm().unwrap().context().unwrap();
        let state = other.eval("({ n: 0 })", "state.js").unwrap();
        let captured = runtime.clone();
        let function = context.function("count", 0, move |cx, _| {
            captured.gc()?;
            let key = other.string("n")?;
            let n = other.get(&state, &key)?.as_number()? + 1.0;
            other.set(&state, &key, &other.number(n)?)?;
            cx.number(n)
        });
        define(&context, "count", &function.unwrap());
        assert_eq!(number(&context, "count(); count()"), 2.0);
        drop(runtime);
        assert_eq!(drops.get(), 0);
        drop(context);
        assert_eq!(drops.get(), 1);
        assert_runtime_is_free();
    }

    #[test]
    fn panics_while_dropping_closures_do_not_leak_the_rest() {
        let _lock = TEST_LOCK.lock().unwrap_or_else(|error| error.into_inner());
        let drops = Rc::new(Cell::new(0));
        let count = drops.clone();
        assert!(catch_unwind(AssertUnwindSafe(move || {
            let runtime = Runtime::new().unwrap();
            let context = runtime.vm().unwrap().context().unwrap();
            for name in ["a", "b", "c", "d"] {
                let run: Box<dyn Fn()> = match name {
                    "b" | "c" => Box::new(|| panic!("expected by the test")),
                    _ => Box::new(|| ()),
                };
                let captured = (OnDrop(count.clone(), Some(run)), runtime.clone());
                let function = context.function(name, 0, move |cx, _| {
                    let _ = &captured;
                    cx.undefined()
                });
                define(&context, name, &function.unwrap());
            }
        }))
        .is_err());
        assert_eq!(drops.get(), 4);
        assert_runtime_is_free();
    }

    #[test]
    fn a_closure_that_panics_on_drop_does_not_abort_an_unwinding_thread() {
        let _lock = TEST_LOCK.lock().unwrap_or_else(|error| error.into_inner());
        let drops = Rc::new(Cell::new(0));
        let count = drops.clone();
        let payload = catch_unwind(AssertUnwindSafe(move || {
            let context = Runtime::new().unwrap().vm().unwrap().context().unwrap();
            let guard = OnDrop(count, Some(Box::new(|| panic!("expected by the test"))));
            let function = context.function("f", 0, move |cx, _| {
                let _ = &guard;
                cx.undefined()
            });
            define(&context, "f", &function.unwrap());
            // Unwinding drops the context, and with it the VM and the closure.
            std::panic::panic_any("first");
        }))
        .unwrap_err();
        assert_eq!(payload.downcast_ref(), Some(&"first"));
        assert_eq!(drops.get(), 1);
        assert_runtime_is_free();
    }

    #[test]
    fn many_closures_that_use_the_engine_are_dropped_iteratively() {
        const COUNT: usize = 20_000;
        let (_lock, runtime, context) = session();
        let other = runtime.vm().unwrap().context().unwrap();
        let drops = Rc::new(Cell::new(0));
        let list = context.array(0).unwrap();
        let push = context.eval("Array.prototype.push", "push.js").unwrap();
        for _ in 0..COUNT {
            let other = other.clone();
            let guard = OnDrop(
                drops.clone(),
                Some(Box::new(move || drop(other.number(0.5).unwrap()))),
            );
            let function = context.function("", 0, move |cx, _| {
                let _ = &guard;
                cx.undefined()
            });
            context.call(&push, &list, &[function.unwrap()]).unwrap();
        }
        assert_eq!(drops.get(), 0);
        drop((push, list, context));
        assert_eq!(drops.get(), COUNT);
    }

    #[test]
    fn a_panic_payload_that_panics_on_drop_does_not_abort() {
        struct Payload;
        impl Drop for Payload {
            fn drop(&mut self) {
                panic!("expected by the test");
            }
        }
        let (_lock, _runtime, context) = session();
        let function = context.function("f", 0, |_, _| std::panic::panic_any(Payload));
        define(&context, "f", &function.unwrap());
        assert_eq!(
            text(&context, "try { f() } catch (e) { e.name }"),
            "TypeError"
        );
    }

    #[test]
    fn the_longest_function_recurses_until_a_range_error() {
        let (_lock, _runtime, context) = session();
        let create = |length| context.function("f", length, |cx, _| cx.undefined());
        assert!(matches!(
            create(MAX_LENGTH + 1),
            Err(Error::Api(ffi::ESCARGOT_INVALID_ARGUMENT))
        ));
        define(&context, "f", &create(MAX_LENGTH).unwrap());
        assert_eq!(number(&context, "f.length"), f64::from(MAX_LENGTH));
        assert_eq!(
            text(
                &context,
                "function g() { f(); g() } try { g() } catch (e) { e.name }"
            ),
            "RangeError"
        );
    }
}
