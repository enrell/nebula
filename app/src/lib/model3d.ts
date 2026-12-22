// 3D models with three.js, loaded only when there is one to show
import * as THREE from 'three';
import { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js';
import { RoomEnvironment } from 'three/examples/jsm/environments/RoomEnvironment.js';

async function load(url: string, path: string): Promise<{ object: THREE.Object3D; clips: THREE.AnimationClip[] }> {
  const ext = path.split('.').pop()!.toLowerCase();
  if (ext === 'stl') {
    const { STLLoader } = await import('three/examples/jsm/loaders/STLLoader.js');
    const g = await new STLLoader().loadAsync(url);
    g.computeVertexNormals();
    const mesh = new THREE.Mesh(g, new THREE.MeshStandardMaterial({ color: 0xb8bcc4, roughness: 0.55, metalness: 0.1 }));
    // printed things have their height on Z
    mesh.rotation.x = -Math.PI / 2;
    return { object: mesh, clips: [] };
  }
  if (ext === 'obj') {
    const { OBJLoader } = await import('three/examples/jsm/loaders/OBJLoader.js');
    const o = await new OBJLoader().loadAsync(url);
    // its materials are in another file: a plain one
    o.traverse((c) => {
      if ((c as THREE.Mesh).isMesh) (c as THREE.Mesh).material = new THREE.MeshStandardMaterial({ color: 0xb8bcc4, roughness: 0.6 });
    });
    return { object: o, clips: [] };
  }
  const { GLTFLoader } = await import('three/examples/jsm/loaders/GLTFLoader.js');
  const g = await new GLTFLoader().loadAsync(url);
  return { object: g.scene, clips: g.animations };
}

function stage(renderer: THREE.WebGLRenderer, object: THREE.Object3D) {
  const scene = new THREE.Scene();
  const pm = new THREE.PMREMGenerator(renderer);
  const env = pm.fromScene(new RoomEnvironment(), 0.04);
  pm.dispose();
  scene.environment = env.texture;
  scene.environmentIntensity = 0.6;
  // at the center, one unit around
  const holder = new THREE.Group();
  holder.add(object);
  const box = new THREE.Box3().setFromObject(object);
  const size = box.getSize(new THREE.Vector3());
  const k = 2 / (Math.max(size.x, size.y, size.z) || 1);
  holder.scale.setScalar(k);
  holder.position.copy(box.getCenter(new THREE.Vector3())).multiplyScalar(-k);
  scene.add(holder);
  const key = new THREE.DirectionalLight(0xffffff, 0.9);
  key.position.set(3, 5, 4);
  scene.add(key);
  const camera = new THREE.PerspectiveCamera(35, 1, 0.01, 100);
  const radius = (size.length() * k) / 2;
  camera.position.set(0.75, 0.45, 1).normalize().multiplyScalar(radius / Math.sin((35 / 2) * (Math.PI / 180)) * 1.02);
  camera.lookAt(0, 0, 0);
  return { scene, camera, env };
}

function dispose(object: THREE.Object3D) {
  object.traverse((c) => {
    const m = c as THREE.Mesh;
    if (!m.isMesh) return;
    m.geometry.dispose();
    for (const mat of [m.material].flat()) {
      for (const v of Object.values(mat)) if (v instanceof THREE.Texture) v.dispose();
      mat.dispose();
    }
  });
}

const make = (canvas?: HTMLCanvasElement) => {
  const r = new THREE.WebGLRenderer({ canvas, antialias: true, alpha: true });
  r.toneMapping = THREE.ACESFilmicToneMapping;
  return r;
};

// one for every small picture: a page has only so many of them
let shared: THREE.WebGLRenderer | null = null;

export async function picture(url: string, path: string, side: number): Promise<string> {
  const { object } = await load(url, path);
  shared ??= make();
  shared.setSize(side, side, false);
  const { scene, camera, env } = stage(shared, object);
  shared.render(scene, camera);
  const b = new Promise<Blob | null>((r) => shared!.domElement.toBlob(r, 'image/webp', 0.9));
  const out = await b;
  dispose(object);
  env.dispose();
  if (!out) throw new Error('no picture');
  return URL.createObjectURL(out);
}

/** a model to turn with the mouse; `spin`: it turns by itself until touched */
export async function show(canvas: HTMLCanvasElement, url: string, path: string, spin: boolean): Promise<{ stop: () => void; triangles: number }> {
  const { object, clips } = await load(url, path);
  const renderer = make(canvas);
  renderer.setPixelRatio(Math.min(devicePixelRatio, 2));
  const { scene, camera, env } = stage(renderer, object);
  const controls = new OrbitControls(camera, canvas);
  controls.enableDamping = true;
  controls.autoRotate = spin;
  controls.autoRotateSpeed = 1.4;
  controls.addEventListener('start', () => (controls.autoRotate = false));
  const fit = () => {
    const w = canvas.clientWidth || 1;
    const h = canvas.clientHeight || 1;
    renderer.setSize(w, h, false);
    camera.aspect = w / h;
    camera.updateProjectionMatrix();
  };
  fit();
  const ro = new ResizeObserver(fit);
  ro.observe(canvas);
  const mixer = clips.length ? new THREE.AnimationMixer(object) : null;
  mixer?.clipAction(clips[0]).play();
  const timer = new THREE.Timer();
  renderer.setAnimationLoop((t) => {
    timer.update(t);
    mixer?.update(timer.getDelta());
    controls.update();
    renderer.render(scene, camera);
  });
  let triangles = 0;
  object.traverse((c) => {
    const g = (c as THREE.Mesh).isMesh ? (c as THREE.Mesh).geometry : null;
    if (g) triangles += (g.index?.count ?? g.attributes.position?.count ?? 0) / 3;
  });
  return {
    triangles: Math.round(triangles),
    stop: () => {
      renderer.setAnimationLoop(null);
      ro.disconnect();
      controls.dispose();
      dispose(object);
      env.dispose();
      renderer.dispose();
      renderer.forceContextLoss();
    },
  };
}
