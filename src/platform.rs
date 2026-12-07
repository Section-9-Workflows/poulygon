// SPDX-License-Identifier: MIT
use crate::geometry::{Frame, Quad};
use std::{ffi::c_void, rc::Rc};

pub use crate::vertex::Vertex;
#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct Metrics {
    pub construct_ms: f64,
    pub submit_ms: f64,
    pub completion_ms: f64,
    pub present_ms: f64,
    pub draws: u32,
    pub index_upload_bytes: u32,
}
#[repr(C)]
pub(crate) struct IndexBatch {
    pub base: u32,
    pub count: u32,
    pub indices: *const u16,
}
extern "C" {
    fn facet_mesh_create(
        display: *mut c_void,
        quads: *const Quad,
        count: u32,
        offset: *const f32,
        mesh: *mut *mut c_void,
        base: *mut u32,
    ) -> i32;
    fn facet_mesh_destroy(display: *mut c_void, mesh: *mut c_void);
    #[cfg(target_os = "windows")]
    fn facet_lighting(
        display: *mut c_void,
        ambient: *const f32,
        diffuse: *const f32,
        direction: *const f32,
    );
    fn facet_scene(
        display: *mut c_void,
        vertices: *const Vertex,
        count: u32,
        batches: *const IndexBatch,
        batch_count: u32,
        matrix: *const f32,
        metrics: *mut Metrics,
    ) -> i32;
    fn facet_open(width: *mut u32, height: *mut u32) -> *mut c_void;
    fn facet_frame(
        display: *mut c_void,
        vertices: *const Vertex,
        count: u32,
        metrics: *mut Metrics,
    ) -> i32;
    fn facet_close(display: *mut c_void) -> i32;
    fn facet_vertex_capacity() -> u32;
    fn facet_indexed_capacity() -> u32;
    fn facet_read_input(display: *mut c_void, bytes: *mut u8, capacity: u32) -> i32;
    fn facet_cpu_seconds() -> f64;
}
pub fn cpu_seconds() -> f64 {
    unsafe { facet_cpu_seconds() }
}
pub(crate) struct NativeDisplay {
    raw: *mut c_void,
}
impl Drop for NativeDisplay {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe {
                facet_close(self.raw);
            }
        }
    }
}
/// A mesh keeps its display and allocation alive until its last frame releases it.
#[derive(Clone)]
pub struct Mesh(pub(crate) Rc<MeshAllocation>);
pub(crate) struct MeshAllocation {
    display: Rc<NativeDisplay>,
    raw: *mut c_void,
    pub base: u32,
    pub quads: usize,
}
impl Drop for MeshAllocation {
    fn drop(&mut self) {
        unsafe {
            facet_mesh_destroy(self.display.raw, self.raw);
        }
    }
}
pub struct Display {
    native: Rc<NativeDisplay>,
    pub width: u32,
    pub height: u32,
}
impl Display {
    /// Changes retained terrain lighting without re-uploading its vertices.
    #[cfg(target_os = "windows")]
    pub fn set_lighting(&mut self, ambient: [f32; 3], diffuse: [f32; 3], direction: [f32; 3]) {
        if ambient
            .iter()
            .chain(&diffuse)
            .chain(&direction)
            .all(|v| v.is_finite())
        {
            unsafe {
                facet_lighting(
                    self.native.raw,
                    ambient.as_ptr(),
                    diffuse.as_ptr(),
                    direction.as_ptr(),
                )
            };
        }
    }

    pub fn open() -> Result<Self, String> {
        let (mut width, mut height) = (0, 0);
        let raw = unsafe { facet_open(&mut width, &mut height) };
        if raw.is_null() {
            Err("native display initialization failed".into())
        } else {
            Ok(Self {
                native: Rc::new(NativeDisplay { raw }),
                width,
                height,
            })
        }
    }
    pub fn capacity(&self) -> usize {
        unsafe { facet_vertex_capacity() as usize }
    }

    /// Maximum indexed draw size; storage grows only as geometry arrives.
    pub fn indexed_capacity(&self) -> usize {
        unsafe { facet_indexed_capacity() as usize }
    }

    /// Reads console text without assigning application actions to its bytes.
    pub fn read_input(&mut self, bytes: &mut [u8]) -> Result<usize, String> {
        if bytes.is_empty() {
            return Ok(0);
        }
        let capacity = u32::try_from(bytes.len()).map_err(|_| "input buffer is too large")?;
        let count = unsafe { facet_read_input(self.native.raw, bytes.as_mut_ptr(), capacity) };
        if count < 0 {
            Err(format!("console input stopped ({count})"))
        } else {
            Ok(count as usize)
        }
    }
    pub fn frame(&mut self, vertices: &[Vertex]) -> Result<(i32, Metrics), String> {
        if vertices.len() > self.indexed_capacity() {
            return Ok((2, Metrics::default()));
        }
        let mut metrics = Metrics::default();
        let result = unsafe {
            facet_frame(
                self.native.raw,
                vertices.as_ptr(),
                vertices.len() as u32,
                &mut metrics,
            )
        };
        if result < 0 {
            Err(format!("native frame failed ({})", result))
        } else {
            Ok((result, metrics))
        }
    }
    /// Uploads geometry once. The offset and frame matrix must use the same local origin.
    pub fn mesh(&mut self, quads: &[Quad], offset: [f32; 3]) -> Result<Mesh, String> {
        let count = u32::try_from(quads.len()).map_err(|_| "mesh is too large")?;
        let mut raw = std::ptr::null_mut();
        let mut base = 0;
        let result = unsafe {
            facet_mesh_create(
                self.native.raw,
                quads.as_ptr(),
                count,
                offset.as_ptr(),
                &mut raw,
                &mut base,
            )
        };
        if result != 0 {
            return Err(format!("mesh upload failed ({result})"));
        }
        Ok(Mesh(Rc::new(MeshAllocation {
            display: self.native.clone(),
            raw,
            base,
            quads: quads.len(),
        })))
    }

    /// Presents retained geometry and the frame's dynamic clip-space triangles together.
    pub fn scene(
        &mut self,
        frame: &mut Frame,
        matrix: [[f32; 4]; 4],
    ) -> Result<(i32, Metrics), String> {
        if frame.vertices().len() > self.indexed_capacity() {
            return Ok((2, Metrics::default()));
        }
        if frame
            .meshes
            .iter()
            .any(|mesh| !Rc::ptr_eq(&self.native, &mesh.0.display))
        {
            return Err("mesh belongs to another display".into());
        }
        let prepare_started = std::time::Instant::now();
        frame.prepare_indices()?;
        let batches: Vec<_> = frame
            .indices
            .iter()
            .enumerate()
            .filter(|(_, v)| !v.is_empty())
            .map(|(i, v)| IndexBatch {
                base: (i * 65536) as u32,
                count: v.len() as u32,
                indices: v.as_ptr(),
            })
            .collect();
        let prepare_ms = prepare_started.elapsed().as_secs_f64() * 1000.0;
        let mut metrics = Metrics::default();
        let result = unsafe {
            facet_scene(
                self.native.raw,
                frame.vertices().as_ptr(),
                frame.vertices().len() as u32,
                batches.as_ptr(),
                batches.len() as u32,
                matrix.as_ptr().cast(),
                &mut metrics,
            )
        };
        metrics.construct_ms += prepare_ms;
        if result < 0 {
            Err(format!("native scene failed ({result})"))
        } else {
            Ok((result, metrics))
        }
    }

    pub fn close(self) -> Result<(), String> {
        let mut native =
            Rc::try_unwrap(self.native).map_err(|_| "display still owns retained meshes")?;
        let result = unsafe { facet_close(native.raw) };
        native.raw = std::ptr::null_mut();
        if result == 0 {
            Ok(())
        } else {
            Err(format!("native cleanup failed ({result})"))
        }
    }
}
