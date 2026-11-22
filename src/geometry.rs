// SPDX-License-Identifier: MIT
//! Colored quads for CPU projection or retained GPU presentation.

pub use crate::vertex::Vertex;

/// Four corners in perimeter order, with one flat color for the native backend.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Quad {
    points: [[f32; 3]; 4],
    color: [u8; 4],
}

impl Quad {
    pub fn points(&self) -> &[[f32; 3]; 4] {
        &self.points
    }

    pub fn new(points: [[f32; 3]; 4], color: [u8; 4]) -> Result<Self, &'static str> {
        if points.iter().flatten().any(|v| !v.is_finite()) {
            return Err("non-finite quad position");
        }
        Ok(Self { points, color })
    }
}

/// Reuses frame storage and refuses overflow before submitting anything to the GPU.
pub struct Frame {
    vertices: Vec<Vertex>,
    capacity: usize,
    #[cfg(feature = "native")]
    pub(crate) meshes: Vec<crate::platform::Mesh>,
    #[cfg(feature = "native")]
    pub(crate) indices: Vec<Vec<u16>>,
    #[cfg(feature = "native")]
    ranges: Vec<std::ops::Range<usize>>,
    #[cfg(feature = "native")]
    cached_ranges: Vec<std::ops::Range<usize>>,
    #[cfg(feature = "native")]
    indices_valid: bool,
}

impl Frame {
    pub fn new(capacity: usize) -> Self {
        Self {
            vertices: Vec::new(),
            capacity,
            #[cfg(feature = "native")]
            meshes: Vec::new(),
            #[cfg(feature = "native")]
            indices: Vec::new(),
            #[cfg(feature = "native")]
            ranges: Vec::new(),
            #[cfg(feature = "native")]
            cached_ranges: Vec::new(),
            #[cfg(feature = "native")]
            indices_valid: false,
        }
    }

    pub fn clear(&mut self) {
        self.vertices.clear();
        #[cfg(feature = "native")]
        {
            self.meshes.clear();
            self.ranges.clear();
        }
    }

    pub fn vertices(&self) -> &[Vertex] {
        &self.vertices
    }

    #[cfg(feature = "native")]
    pub fn mesh(
        &mut self,
        mesh: &crate::platform::Mesh,
        ranges: impl Iterator<Item = std::ops::Range<usize>>,
    ) -> Result<(), &'static str> {
        self.meshes.push(mesh.clone());
        for range in ranges {
            if range.start > range.end || range.end > mesh.0.quads {
                return Err("invalid mesh range");
            }
            if range.is_empty() {
                continue;
            }
            let base = mesh.0.base as usize;
            let vertices = base + range.start * 4..base + range.end * 4;
            if let Some(previous) = self.ranges.last_mut().filter(|r| r.end == vertices.start) {
                previous.end = vertices.end;
            } else {
                self.ranges.push(vertices);
            }
        }
        Ok(())
    }

    #[cfg(feature = "native")]
    pub(crate) fn prepare_indices(&mut self) -> Result<(), &'static str> {
        if self.indices_valid && self.ranges == self.cached_ranges {
            return Ok(());
        }
        self.indices_valid = false;
        for page in &mut self.indices {
            page.clear();
        }
        for range in &self.ranges {
            for vertex in range.clone().step_by(4) {
                let page = vertex / 65536;
                if self.indices.len() <= page {
                    self.indices.resize_with(page + 1, Vec::new);
                }
                let out = &mut self.indices[page];
                if out.len() > 0x3fffff - 6 {
                    return Err("index window exceeds draw capacity");
                }
                out.try_reserve(6)
                    .map_err(|_| "could not allocate mesh indices")?;
                let base = (vertex % 65536) as u16;
                out.extend_from_slice(&[base, base + 1, base + 2, base, base + 2, base + 3]);
            }
        }
        self.cached_ranges.clone_from(&self.ranges);
        self.indices_valid = true;
        Ok(())
    }

    pub fn index_count(&self) -> usize {
        let count = self.vertices.len();
        #[cfg(feature = "native")]
        let count = count + self.ranges.iter().map(|r| r.len() / 4 * 6).sum::<usize>();
        count
    }

    /// Appends a retained mesh using a column-major local-to-clip matrix.
    /// A refused mesh leaves the previous frame contents intact.
    pub fn append(&mut self, quads: &[Quad], matrix: [[f32; 4]; 4]) -> Result<(), &'static str> {
        if matrix.iter().flatten().any(|v| !v.is_finite()) {
            return Err("non-finite view matrix");
        }
        let start = self.vertices.len();
        for quad in quads {
            let clip = quad.points.map(|p| {
                std::array::from_fn::<_, 4, _>(|row| {
                    matrix[0][row] * p[0]
                        + matrix[1][row] * p[1]
                        + matrix[2][row] * p[2]
                        + matrix[3][row]
                })
            });
            if clip.iter().flatten().any(|v| !v.is_finite()) {
                self.vertices.truncate(start);
                return Err("non-finite projected position");
            }
            // SGX clips intersecting faces; only wholly outside faces are rejected here.
            if (0..3).any(|axis| {
                clip.iter().all(|p| p[axis] < -p[3]) || clip.iter().all(|p| p[axis] > p[3])
            }) {
                continue;
            }
            if self.capacity.saturating_sub(self.vertices.len()) < 6 {
                self.vertices.truncate(start);
                return Err("visible geometry exceeds the native frame capacity");
            }
            if self.vertices.try_reserve(6).is_err() {
                self.vertices.truncate(start);
                return Err("could not allocate frame geometry");
            }
            let color = quad.color.map(|v| f32::from(v) / 255.0);
            for corner in [0, 1, 2, 0, 2, 3] {
                self.vertices.push(Vertex {
                    position: clip[corner],
                    color,
                });
            }
        }
        Ok(())
    }
}
